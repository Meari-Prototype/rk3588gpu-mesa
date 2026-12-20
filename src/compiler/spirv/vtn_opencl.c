/*
 * Copyright © 2018 Red Hat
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
 *
 * Authors:
 *    Rob Clark (robdclark@gmail.com)
 */

#include "math.h"
#include "nir/nir_builtin_builder.h"

#include "util/u_printf.h"
#include "vtn_private.h"
#include "OpenCL.std.h"

typedef nir_def *(*nir_handler)(struct vtn_builder *b,
                                    uint32_t opcode,
                                    unsigned num_srcs, nir_def **srcs,
                                    struct vtn_type **src_types,
                                    const struct vtn_type *dest_type);

static int to_llvm_address_space(SpvStorageClass mode)
{
   switch (mode) {
   case SpvStorageClassPrivate:
   case SpvStorageClassFunction: return 0;
   case SpvStorageClassCrossWorkgroup: return 1;
   case SpvStorageClassUniform:
   case SpvStorageClassUniformConstant: return 2;
   case SpvStorageClassWorkgroup: return 3;
   case SpvStorageClassGeneric: return 4;
   default: return -1;
   }
}


static void
vtn_opencl_mangle(const char *in_name,
                  uint32_t const_mask,
                  int ntypes, struct vtn_type **src_types,
                  bool upcast_fp16,
                  char **outstring)
{
   char local_name[256] = "";
   char *args_str = local_name + sprintf(local_name, "_Z%zu%s", strlen(in_name), in_name);

   for (unsigned i = 0; i < ntypes; ++i) {
      const struct glsl_type *type = src_types[i]->type;
      enum vtn_base_type base_type = src_types[i]->base_type;
      if (src_types[i]->base_type == vtn_base_type_pointer) {
         *(args_str++) = 'P';
         int address_space = to_llvm_address_space(src_types[i]->storage_class);
         if (address_space > 0)
            args_str += sprintf(args_str, "U3AS%d", address_space);

         type = src_types[i]->pointed->type;
         base_type = src_types[i]->pointed->base_type;
      }

      if (const_mask & (1 << i))
         *(args_str++) = 'K';

      unsigned num_elements = glsl_get_components(type);
      if (num_elements > 1) {
         /* Vectors are not treated as built-ins for mangling, so check for substitution.
          * In theory, we'd need to know which substitution value this is. In practice,
          * the functions we need from libclc only support 1
          */
         bool substitution = false;
         for (unsigned j = 0; j < i; ++j) {
            const struct glsl_type *other_type = src_types[j]->base_type == vtn_base_type_pointer ?
               src_types[j]->pointed->type : src_types[j]->type;
            if (type == other_type) {
               substitution = true;
               break;
            }
         }

         if (substitution) {
            args_str += sprintf(args_str, "S_");
            continue;
         } else
            args_str += sprintf(args_str, "Dv%d_", num_elements);
      }

      const char *suffix = NULL;

      enum glsl_base_type glsl_base_type = glsl_get_base_type(type);
      if (glsl_base_type == GLSL_TYPE_FLOAT16 && upcast_fp16)
         glsl_base_type = GLSL_TYPE_FLOAT;

      switch (base_type) {
      case vtn_base_type_sampler: suffix = "11ocl_sampler"; break;
      case vtn_base_type_event: suffix = "9ocl_event"; break;
      default: {
         const char *primitives[] = {
            [GLSL_TYPE_UINT] = "j",
            [GLSL_TYPE_INT] = "i",
            [GLSL_TYPE_FLOAT] = "f",
            [GLSL_TYPE_FLOAT16] = "Dh",
            [GLSL_TYPE_DOUBLE] = "d",
            [GLSL_TYPE_UINT8] = "h",
            [GLSL_TYPE_INT8] = "c",
            [GLSL_TYPE_UINT16] = "t",
            [GLSL_TYPE_INT16] = "s",
            [GLSL_TYPE_UINT64] = "m",
            [GLSL_TYPE_INT64] = "l",
            [GLSL_TYPE_BOOL] = "b",
            [GLSL_TYPE_ERROR] = NULL,
         };
         assert(glsl_base_type < ARRAY_SIZE(primitives) && primitives[glsl_base_type]);
         suffix = primitives[glsl_base_type];
         break;
      }
      }
      args_str += sprintf(args_str, "%s", suffix);
   }

   *outstring = strdup(local_name);
}

static nir_function *mangle_and_find(struct vtn_builder *b,
                                     const char *name,
                                     uint8_t try_fp16_lowering,
                                     uint32_t const_mask,
                                     uint32_t num_srcs,
                                     struct vtn_type **src_types)
{
   char *mname;
   char *fp16_name = NULL;

   vtn_opencl_mangle(name, const_mask, num_srcs, src_types, false, &mname);

   /* try and find in current shader first. */
   nir_function *found = nir_shader_get_function_for_name(b->shader, mname);

   /* if not found here find in clc shader and create a decl mirroring it */
   if (!found && b->options->clc_shader && b->options->clc_shader != b->shader) {
      found = nir_shader_get_function_for_name(b->options->clc_shader, mname);

      /* try upcasting fp16 */
      if (!found && try_fp16_lowering) {
         fp16_name = mname;
         vtn_opencl_mangle(name, const_mask, num_srcs, src_types, true, &mname);
         found = nir_shader_get_function_for_name(b->options->clc_shader, mname);
      }

      if (found) {
         nir_function *decl = nir_function_create(b->shader, mname);
         decl->num_params = found->num_params;
         decl->params = ralloc_array(b->shader, nir_parameter, decl->num_params);
         for (unsigned i = 0; i < decl->num_params; i++) {
            decl->params[i] = found->params[i];
            decl->params[i].name = ralloc_strdup(b->shader, found->params[i].name);
         }
         found = decl;

         if (fp16_name) {
            nir_function *fp16_decl = nir_function_create(b->shader, fp16_name);
            found = fp16_decl;

            fp16_decl->num_params = decl->num_params;
            fp16_decl->params = ralloc_array(b->shader, nir_parameter, fp16_decl->num_params);
            for (unsigned i = 0; i < fp16_decl->num_params; i++) {
               fp16_decl->params[i] = decl->params[i];
               if (try_fp16_lowering & (1 << i)) {
                  fp16_decl->params[i].type = glsl_f16vec_type(glsl_get_vector_elements(fp16_decl->params[i].type));
                  if (!fp16_decl->params[i].is_return) {
                     assert(fp16_decl->params[i].bit_size == 32);
                     fp16_decl->params[i].bit_size = 16;
                  }
               }
            }
            fp16_decl->impl = nir_function_impl_create(fp16_decl);

            nir_builder nb_saved = b->nb;
            b->nb = nir_builder_at(nir_before_impl(fp16_decl->impl));

            nir_variable *ret_tmp = nir_local_variable_create(b->nb.impl, glsl_get_bare_type(decl->params[0].type), "return_tmp");
            nir_deref_instr *ret_deref = nir_build_deref_var(&b->nb, ret_tmp);
            nir_call_instr *call = nir_call_instr_create(b->nb.shader, decl);

            call->params[0] = nir_src_for_ssa(&ret_deref->def);
            for (unsigned i = 1; i < fp16_decl->num_params; i++) {
               nir_def *param = nir_load_param(&b->nb, i);
               if (try_fp16_lowering & (1 << i))
                  param = nir_f2f32(&b->nb, param);
               call->params[i] = nir_src_for_ssa(param);
            }
            nir_builder_instr_insert(&b->nb, &call->instr);

            nir_def *res_val = nir_f2f16(&b->nb, nir_load_deref(&b->nb, ret_deref));
            nir_def *ret = nir_load_param(&b->nb, 0);
            ret_deref = nir_build_deref_cast(&b->nb, ret, nir_var_function_temp, fp16_decl->params[1].type, 0);
            nir_store_deref(&b->nb, ret_deref, res_val, -1);
            b->nb = nb_saved;
         }
      }
   }
   if (!found)
      vtn_fail("Can't find clc function %s\n", mname);
   free(mname);
   free(fp16_name);
   return found;
}

static bool call_mangled_function(struct vtn_builder *b,
                                  const char *name,
                                  uint8_t try_fp16_lowering,
                                  uint32_t const_mask,
                                  uint32_t num_srcs,
                                  struct vtn_type **src_types,
                                  const struct vtn_type *dest_type,
                                  nir_def **srcs,
                                  nir_deref_instr **ret_deref_ptr)
{
   nir_function *found = mangle_and_find(b, name, try_fp16_lowering, const_mask, num_srcs, src_types);
   if (!found)
      return false;

   nir_call_instr *call = nir_call_instr_create(b->shader, found);

   nir_deref_instr *ret_deref = NULL;
   uint32_t param_idx = 0;
   if (dest_type) {
      nir_variable *ret_tmp = nir_local_variable_create(b->nb.impl,
                                                        glsl_get_bare_type(dest_type->type),
                                                        "return_tmp");
      ret_deref = nir_build_deref_var(&b->nb, ret_tmp);
      call->params[param_idx++] = nir_src_for_ssa(&ret_deref->def);
   }

   for (unsigned i = 0; i < num_srcs; i++)
      call->params[param_idx++] = nir_src_for_ssa(srcs[i]);
   nir_builder_instr_insert(&b->nb, &call->instr);

   *ret_deref_ptr = ret_deref;
   return true;
}

static void
handle_instr(struct vtn_builder *b, uint32_t opcode,
             const uint32_t *w_src, unsigned num_srcs, const uint32_t *w_dest, nir_handler handler)
{
   struct vtn_type *dest_type = w_dest ? vtn_get_type(b, w_dest[0]) : NULL;

   nir_def *srcs[5] = { NULL };
   struct vtn_type *src_types[5] = { NULL };
   vtn_assert(num_srcs <= ARRAY_SIZE(srcs));
   for (unsigned i = 0; i < num_srcs; i++) {
      struct vtn_value *val = vtn_untyped_value(b, w_src[i]);
      struct vtn_ssa_value *ssa = vtn_ssa_value(b, w_src[i]);
      srcs[i] = ssa->def;
      src_types[i] = val->type;
   }

   nir_def *result = handler(b, opcode, num_srcs, srcs, src_types, dest_type);
   if (result) {
      vtn_push_nir_ssa(b, w_dest[1], result);
   } else {
      vtn_assert(dest_type == NULL);
   }
}

static nir_op
nir_alu_op_for_opencl_opcode(struct vtn_builder *b,
                             enum OpenCLstd_Entrypoints opcode)
{
   switch (opcode) {
   case OpenCLstd_Fabs: return nir_op_fabs;
   case OpenCLstd_SAbs: return nir_op_iabs;
   case OpenCLstd_SAdd_sat: return nir_op_iadd_sat;
   case OpenCLstd_UAdd_sat: return nir_op_uadd_sat;
   case OpenCLstd_Ceil: return nir_op_fceil;
   case OpenCLstd_Floor: return nir_op_ffloor;
   case OpenCLstd_SHadd: return nir_op_ihadd;
   case OpenCLstd_UHadd: return nir_op_uhadd;
   case OpenCLstd_Fmax: return nir_op_fmax;
   case OpenCLstd_SMax: return nir_op_imax;
   case OpenCLstd_UMax: return nir_op_umax;
   case OpenCLstd_Fmin: return nir_op_fmin;
   case OpenCLstd_SMin: return nir_op_imin;
   case OpenCLstd_UMin: return nir_op_umin;
   case OpenCLstd_Mix: return nir_op_flrp;
   case OpenCLstd_Native_cos: return nir_op_fcos;
   case OpenCLstd_Native_divide: return nir_op_fdiv;
   case OpenCLstd_Native_exp2: return nir_op_fexp2;
   case OpenCLstd_Native_log2: return nir_op_flog2;
   case OpenCLstd_Native_powr: return nir_op_fpow;
   case OpenCLstd_Native_recip: return nir_op_frcp;
   case OpenCLstd_Native_rsqrt: return nir_op_frsq;
   case OpenCLstd_Native_sin: return nir_op_fsin;
   case OpenCLstd_Native_sqrt: return nir_op_fsqrt;
   case OpenCLstd_SMul_hi: return nir_op_imul_high;
   case OpenCLstd_UMul_hi: return nir_op_umul_high;
   case OpenCLstd_Popcount: return nir_op_bit_count;
   case OpenCLstd_SRhadd: return nir_op_irhadd;
   case OpenCLstd_URhadd: return nir_op_urhadd;
   case OpenCLstd_Rsqrt: return nir_op_frsq;
   case OpenCLstd_Sign: return nir_op_fsign;
   case OpenCLstd_Sqrt: return nir_op_fsqrt;
   case OpenCLstd_SSub_sat: return nir_op_isub_sat;
   case OpenCLstd_USub_sat: return nir_op_usub_sat;
   case OpenCLstd_Trunc: return nir_op_ftrunc;
   case OpenCLstd_Rint: return nir_op_fround_even;
   case OpenCLstd_Half_divide: return nir_op_fdiv;
   case OpenCLstd_Half_recip: return nir_op_frcp;
   /* uhm... */
   case OpenCLstd_UAbs: return nir_op_mov;
   // we could do better
   case OpenCLstd_FMin_common: return nir_op_fmin;
   case OpenCLstd_FMax_common: return nir_op_fmax;
   default:
      vtn_fail("No NIR equivalent");
   }
}

static nir_def *
handle_alu(struct vtn_builder *b, uint32_t opcode,
           unsigned num_srcs, nir_def **srcs, struct vtn_type **src_types,
           const struct vtn_type *dest_type)
{
   nir_def *ret = nir_build_alu(&b->nb, nir_alu_op_for_opencl_opcode(b, (enum OpenCLstd_Entrypoints)opcode),
                                    srcs[0], srcs[1], srcs[2], NULL);
   if (opcode == OpenCLstd_Popcount)
      ret = nir_u2uN(&b->nb, ret, glsl_get_bit_size(dest_type->type));
   return ret;
}

#define REMAP(op, str) [OpenCLstd_##op] = { str }
static const struct {
   const char *fn;
} remap_table[] = {
   REMAP(Distance, "distance"),
   REMAP(Fast_distance, "fast_distance"),
   REMAP(Fast_length, "fast_length"),
   REMAP(Fast_normalize, "fast_normalize"),
   REMAP(Half_rsqrt, "half_rsqrt"),
   REMAP(Half_sqrt, "half_sqrt"),
   REMAP(Length, "length"),
   REMAP(Normalize, "normalize"),
   REMAP(Degrees, "degrees"),
   REMAP(Radians, "radians"),
   REMAP(Rotate, "rotate"),
   REMAP(Smoothstep, "smoothstep"),
   REMAP(Step, "step"),

   REMAP(Pow, "pow"),
   REMAP(Pown, "pown"),
   REMAP(Powr, "powr"),
   REMAP(Rootn, "rootn"),
   REMAP(Modf, "modf"),

   REMAP(Acos, "acos"),
   REMAP(Acosh, "acosh"),
   REMAP(Acospi, "acospi"),
   REMAP(Asin, "asin"),
   REMAP(Asinh, "asinh"),
   REMAP(Asinpi, "asinpi"),
   REMAP(Atan, "atan"),
   REMAP(Atan2, "atan2"),
   REMAP(Atanh, "atanh"),
   REMAP(Atanpi, "atanpi"),
   REMAP(Atan2pi, "atan2pi"),
   REMAP(Cos, "cos"),
   REMAP(Cosh, "cosh"),
   REMAP(Cospi, "cospi"),
   REMAP(Sin, "sin"),
   REMAP(Sinh, "sinh"),
   REMAP(Sinpi, "sinpi"),
   REMAP(Tan, "tan"),
   REMAP(Tanh, "tanh"),
   REMAP(Tanpi, "tanpi"),
   REMAP(Sincos, "sincos"),
   REMAP(Fract, "fract"),
   REMAP(Frexp, "frexp"),
   REMAP(Fma, "fma"),
   REMAP(Fmod, "fmod"),

   REMAP(Half_cos, "cos"),
   REMAP(Half_exp, "exp"),
   REMAP(Half_exp2, "exp2"),
   REMAP(Half_exp10, "exp10"),
   REMAP(Half_log, "log"),
   REMAP(Half_log2, "log2"),
   REMAP(Half_log10, "log10"),
   REMAP(Half_powr, "powr"),
   REMAP(Half_sin, "sin"),
   REMAP(Half_tan, "tan"),

   REMAP(Remainder, "remainder"),
   REMAP(Remquo, "remquo"),
   REMAP(Hypot, "hypot"),
   REMAP(Exp, "exp"),
   REMAP(Exp2, "exp2"),
   REMAP(Exp10, "exp10"),
   REMAP(Expm1, "expm1"),
   REMAP(Ldexp, "ldexp"),

   REMAP(Ilogb, "ilogb"),
   REMAP(Log, "log"),
   REMAP(Log2, "log2"),
   REMAP(Log10, "log10"),
   REMAP(Log1p, "log1p"),
   REMAP(Logb, "logb"),

   REMAP(Cbrt, "cbrt"),
   REMAP(Erfc, "erfc"),
   REMAP(Erf, "erf"),

   REMAP(Lgamma, "lgamma"),
   REMAP(Lgamma_r, "lgamma_r"),
   REMAP(Tgamma, "tgamma"),

   REMAP(UMad_sat, "mad_sat"),
   REMAP(SMad_sat, "mad_sat"),

   REMAP(Shuffle, "shuffle"),
   REMAP(Shuffle2, "shuffle2"),
};
#undef REMAP

static const char *remap_clc_opcode(enum OpenCLstd_Entrypoints opcode)
{
   if (opcode >= (sizeof(remap_table) / sizeof(const char *)))
      return NULL;
   return remap_table[opcode].fn;
}

static struct vtn_type *
get_pointer_type(struct vtn_builder *b, struct vtn_type *t, SpvStorageClass storage_class)
{
   struct vtn_type *ret = vtn_zalloc(b, struct vtn_type);
   ret->type = nir_address_format_to_glsl_type(
            vtn_mode_to_address_format(
               b, vtn_storage_class_to_mode(b, storage_class, NULL, NULL)));
   ret->length = glsl_get_vector_elements(ret->type);
   ret->base_type = vtn_base_type_pointer;
   ret->storage_class = storage_class;
   ret->pointed = t;
   return ret;
}

static struct vtn_type *
get_signed_type(struct vtn_builder *b, struct vtn_type *t)
{
   if (t->base_type == vtn_base_type_pointer) {
      return get_pointer_type(b, get_signed_type(b, t->pointed), t->storage_class);
   }
   return vtn_type_from_glsl(
      b, glsl_vector_type(glsl_signed_base_type_of(glsl_get_base_type(t->type)),
                          glsl_get_vector_elements(t->type)));
}

static uint8_t fp16_lowering_supported(enum OpenCLstd_Entrypoints opcode)
{
   /* libclc has very limited fp16 compatibility */
   switch (opcode) {
   case OpenCLstd_Acos:
   case OpenCLstd_Acosh:
   case OpenCLstd_Acospi:
   case OpenCLstd_Asin:
   case OpenCLstd_Asinh:
   case OpenCLstd_Asinpi:
   case OpenCLstd_Atan:
   case OpenCLstd_Atan2:
   case OpenCLstd_Atanh:
   case OpenCLstd_Atanpi:
   case OpenCLstd_Atan2pi:
   case OpenCLstd_Cbrt:
   case OpenCLstd_Cos:
   case OpenCLstd_Cosh:
   case OpenCLstd_Cospi:
   case OpenCLstd_Degrees:
   case OpenCLstd_Distance:
   case OpenCLstd_Erf:
   case OpenCLstd_Erfc:
   case OpenCLstd_Exp:
   case OpenCLstd_Exp2:
   case OpenCLstd_Exp10:
   case OpenCLstd_Expm1:
   case OpenCLstd_Fma:
   case OpenCLstd_Fmod:
   case OpenCLstd_Fract:
   case OpenCLstd_Hypot:
   case OpenCLstd_Ilogb:
   case OpenCLstd_Length:
   case OpenCLstd_Lgamma:
   case OpenCLstd_Log:
   case OpenCLstd_Log2:
   case OpenCLstd_Log10:
   case OpenCLstd_Log1p:
   case OpenCLstd_Logb:
   case OpenCLstd_Modf:
   case OpenCLstd_Pow:
   case OpenCLstd_Powr:
   case OpenCLstd_Radians:
   case OpenCLstd_Remainder:
   case OpenCLstd_Smoothstep:
   case OpenCLstd_Step:
   case OpenCLstd_Sin:
   case OpenCLstd_Sinh:
   case OpenCLstd_Sinpi:
   case OpenCLstd_Tan:
   case OpenCLstd_Tanh:
   case OpenCLstd_Tanpi:
   case OpenCLstd_Tgamma:
      return 0xff;
   case OpenCLstd_Frexp:
   case OpenCLstd_Ldexp:
   case OpenCLstd_Lgamma_r:
   case OpenCLstd_Pown:
   case OpenCLstd_Remquo:
   case OpenCLstd_Rootn:
      /* second argument shouldn't be touched at all */
      return 0xff ^ (1 << 2);
   /* the second argument is a pointer to a float
    * a new enough libclc supports it though
    */
   case OpenCLstd_Sincos:
   default:
      return 0;
   }
}

static nir_def *
handle_clc_fn(struct vtn_builder *b, enum OpenCLstd_Entrypoints opcode,
              int num_srcs,
              nir_def **srcs,
              struct vtn_type **src_types,
              const struct vtn_type *dest_type)
{
   const char *name = remap_clc_opcode(opcode);
   if (!name)
       return NULL;

   /* Some functions which take params end up with uint (or pointer-to-uint) being passed,
    * which doesn't mangle correctly when the function expects int or pointer-to-int.
    * See https://www.khronos.org/registry/spir-v/specs/unified1/SPIRV.html#_a_id_unsignedsigned_a_unsigned_versus_signed_integers
    */
   int signed_param = -1;
   switch (opcode) {
   case OpenCLstd_Frexp:
   case OpenCLstd_Lgamma_r:
   case OpenCLstd_Pown:
   case OpenCLstd_Rootn:
   case OpenCLstd_Ldexp:
      signed_param = 1;
      break;
   case OpenCLstd_Remquo:
      signed_param = 2;
      break;
   case OpenCLstd_SMad_sat: {
      /* All parameters need to be converted to signed */
      src_types[0] = src_types[1] = src_types[2] = get_signed_type(b, src_types[0]);
      break;
   }
   default: break;
   }

   if (signed_param >= 0) {
      src_types[signed_param] = get_signed_type(b, src_types[signed_param]);
   }

   nir_deref_instr *ret_deref = NULL;

   uint8_t try_fp16_lowering = fp16_lowering_supported(opcode);
   if (!call_mangled_function(b, name, try_fp16_lowering, 0, num_srcs, src_types,
                              dest_type, srcs, &ret_deref))
      return NULL;

   return ret_deref ? nir_load_deref(&b->nb, ret_deref) : NULL;
}

/*
 * libclc（LLVM 20.1.8，spirv-mesa3d 目标）有几个函数不满足 OpenCL C 规范：
 *
 * - sinpi、cospi、tanpi 在结果为零时取错符号。规范第 7.5.1 节要求 sinpi(n)
 *   取 x 的符号、cospi(n + 0.5) 为 +0、tanpi(n) 对偶数 n 取 x 的符号而对奇数
 *   n 取反；libclc 按"整数部分的奇偶"翻转符号，整数（或半整数）输入的零号
 *   正好相反。这里在 libclc 的结果为零时按规范重写符号。
 * - erfc 在 x >= 1.25 用 exp(-z*z - 0.5625) * exp((z - x)(z + x) + R/S) / x，
 *   z 只截掉低 12 位尾数（fdlibm 原式截 13 位），z*z - 0.5625 在 |x| 约 1.85
 *   以上不能用 float 精确表示，舍入误差经 exp 放大：x 约 8 时达 60 多 ulp，
 *   超过规范第 7.4 节的 16 ulp。这里对 32 位按 fdlibm 的截法重算这一段。
 * - tgamma 用 exp(lgamma(|x|))：lgamma 在 |x| 较大时的绝对误差经 exp 放大成
 *   几十 ulp；x = ±0 返回 +inf（规范要求 ±inf）；|x| 较大的负非整数在
 *   Γ(|x|) 溢出后返回 +inf（规范要求带符号的 0）。这里对 16、32 位整个替换。
 *
 * 这些实现只在 OpenCL 内核里用到（OpenCL.std 扩展指令）。运算一律标
 * nir_fp_exact：双 float 的余项（fma(a, b, -a*b) 或 Dekker 拆分）不能被
 * 代数化简消掉。OpenCL 内核在 vtn 里按非结构化控制流生成，这里只能用
 * bcsel 选值，不能插入 NIR 的 if 与循环。
 */

/* 以 32 位 float 调用 libclc 的单参数函数，分量数与 x 相同 */
static nir_def *
vtn_cl_libclc_f32(struct vtn_builder *b, const char *name, nir_def *x)
{
   assert(x->bit_size == 32);
   struct vtn_type *type = vtn_type_from_glsl(
      b, glsl_vector_type(GLSL_TYPE_FLOAT, x->num_components));
   struct vtn_type *src_types[1] = { type };
   nir_deref_instr *ret_deref = NULL;

   if (!call_mangled_function(b, name, 0, 0, 1, src_types, type, &x,
                              &ret_deref))
      vtn_fail("Can't find clc function %s", name);
   return nir_load_deref(&b->nb, ret_deref);
}

/* Horner 求值，c[0] 是最高次项系数 */
static nir_def *
vtn_cl_horner(nir_builder *nb, nir_def *x, const float *c, unsigned n)
{
   nir_def *acc = nir_imm_floatN_t(nb, c[0], x->bit_size);
   for (unsigned i = 1; i < n; i++)
      acc = nir_ffma(nb, acc, x, nir_imm_floatN_t(nb, c[i], x->bit_size));
   return acc;
}

/* a / d：倒数乘法后用 fma 求残差修正一次，商的误差约 0.5 ulp。
 * 后端的 fdiv 只是 a * rcp(d)，误差 1.5～2 ulp，这里的误差预算不够用。
 * 调用方保证 d 是有限的规格化数。 */
static nir_def *
vtn_cl_div(nir_builder *nb, nir_def *a, nir_def *d)
{
   nir_def *r = nir_frcp(nb, d);
   nir_def *q = nir_fmul(nb, a, r);
   nir_def *e = nir_ffma(nb, nir_fneg(nb, q), d, a);
   return nir_ffma(nb, e, r, q);
}

/* a*b 的舍入误差 a*b - p（p 是 a*b 的 float 舍入值），结果精确。后端有融合
 * fma 时用一条 ffma；后端把 ffma 拆成乘加时（llvmpipe 等）改用 Dekker 拆分，
 * 只用精确的乘法与加减。a 可以接近 FLT_MAX，乘拆分常数 4097 会溢出，所以
 * 先缩小 2^16 再拆、拆完放回（乘 2 的幂是精确的）。调用方保证 |b| < 2^20、
 * |a| >= 2^-100。 */
static nir_def *
vtn_cl_mul_err(nir_builder *nb, nir_def *a, nir_def *b, nir_def *p)
{
   if (!nb->shader->options->lower_ffma32)
      return nir_ffma(nb, a, b, nir_fneg(nb, p));

   nir_def *as = nir_fmul_imm(nb, a, 0x1p-16);
   nir_def *ca = nir_fmul_imm(nb, as, 4097.0);
   nir_def *ah =
      nir_fmul_imm(nb, nir_fsub(nb, ca, nir_fsub(nb, ca, as)), 0x1p16);
   nir_def *al = nir_fsub(nb, a, ah);
   nir_def *cb = nir_fmul_imm(nb, b, 4097.0);
   nir_def *bh = nir_fsub(nb, cb, nir_fsub(nb, cb, b));
   nir_def *bl = nir_fsub(nb, b, bh);
   nir_def *e = nir_fsub(nb, nir_fmul(nb, ah, bh), p);
   e = nir_fadd(nb, e, nir_fmul(nb, ah, bl));
   e = nir_fadd(nb, e, nir_fmul(nb, al, bh));
   return nir_fadd(nb, e, nir_fmul(nb, al, bl));
}

/* sinpi、cospi、tanpi 的零号修正（任意位宽） */
static nir_def *
vtn_cl_fix_pi_zero(nir_builder *nb, enum OpenCLstd_Entrypoints opcode,
                   nir_def *x, nir_def *ret)
{
   nir_def *zero = nir_imm_floatN_t(nb, 0.0, x->bit_size);
   nir_def *signed_zero = nir_copysign(nb, zero, x);
   nir_def *fixed;

   switch (opcode) {
   case OpenCLstd_Sinpi:
      /* 结果为零只在 x 为整数（或下溢）时出现，取 x 的符号 */
      fixed = signed_zero;
      break;
   case OpenCLstd_Cospi:
      /* 结果为零只在 x 为 n + 0.5 时出现，一律 +0 */
      fixed = zero;
      break;
   case OpenCLstd_Tanpi: {
      /* 结果为零只在 x 为整数（或下溢）时出现：偶数取 x 的符号，奇数取反。
       * x 为整数时 fract(x / 2) 只有 0 与 0.5 两种取值；x 很小时它不等于
       * 0.5，按偶数处理 */
      nir_def *odd =
         nir_feq_imm(nb, nir_ffract(nb, nir_fmul_imm(nb, x, 0.5)), 0.5);
      fixed = nir_bcsel(nb, odd, nir_fneg(nb, signed_zero), signed_zero);
      break;
   }
   default:
      UNREACHABLE("not a pi function");
   }

   return nir_bcsel(nb, nir_feq(nb, ret, zero), fixed, ret);
}

/* erfc 在 [1.25, 28) 上的 32 位实现（fdlibm 的有理逼近，系数与 libclc 相同）。
 * erfc(x) = exp(-z*z - 0.5625) * exp((z - x)(z + x) + R(t)/S(t)) / x，
 * t = 1/(x*x)，z 是 x 截掉低 13 位尾数（只留 11 位有效位）：z*z 与
 * -z*z - 0.5625 在 x < 28 时都能用 float 精确表示，不依赖融合 fma
 * （llvmpipe 等后端把 ffma 拆成乘加）。libclc 只截低 12 位，这一步不精确。
 * 除法用 vtn_cl_div。在 PC 上按同一运算顺序做 float32 仿真（按 libclc 的 exp
 * 写法），[1.25, 10.1) 上最大误差约 3.2 ulp，ffma 拆成乘加时约 3.8 ulp。
 * x 约 9.3 以上时 exp(-z*z - 0.5625) 低于最小规格化数，libclc 的 exp 返回
 * 0，结果也是 0，与原实现相同；不支持 float 次正规数的设备上规范允许这样。 */
static nir_def *
vtn_cl_erfc_tail(struct vtn_builder *b, nir_def *x)
{
   /* [1.25, 1/0.35) 的系数，最高次在前 */
   static const float ra[] = {
      -9.8143291473e+00f, -8.1287437439e+01f, -1.8460508728e+02f,
      -1.6239666748e+02f, -6.2375331879e+01f, -1.0558626175e+01f,
      -6.9385856390e-01f, -9.8649440333e-03f,
   };
   static const float sa[] = {
      -6.0424413532e-02f, 6.5702495575e+00f, 1.0863500214e+02f,
      4.2900814819e+02f,  6.4538726807e+02f, 4.3456588745e+02f,
      1.3765776062e+02f,  1.9651271820e+01f,
   };
   /* [1/0.35, 28) 的系数，最高次在前 */
   static const float rb[] = {
      -4.8351919556e+02f, -1.0250950928e+03f, -6.3756646729e+02f,
      -1.6063638306e+02f, -1.7757955551e+01f, -7.9928326607e-01f,
      -9.8649431020e-03f,
   };
   static const float sb[] = {
      -2.2440952301e+01f, 4.7452853394e+02f, 2.5530502930e+03f,
      3.1998581543e+03f,  1.5367296143e+03f, 3.2579251099e+02f,
      3.0338060379e+01f,
   };
   nir_builder *nb = &b->nb;

   nir_def *ax = nir_fabs(nb, x);
   nir_def *t = vtn_cl_div(nb, nir_imm_float(nb, 1.0f), nir_fmul(nb, ax, ax));

   nir_def *near = nir_flt_imm(nb, ax, 0x1.6db6dap+1);
   nir_def *u = nir_bcsel(nb, near, vtn_cl_horner(nb, t, ra, ARRAY_SIZE(ra)),
                          vtn_cl_horner(nb, t, rb, ARRAY_SIZE(rb)));
   nir_def *v = nir_bcsel(nb, near, vtn_cl_horner(nb, t, sa, ARRAY_SIZE(sa)),
                          vtn_cl_horner(nb, t, sb, ARRAY_SIZE(sb)));
   v = nir_ffma(nb, t, v, nir_imm_float(nb, 1.0f));
   nir_def *q = vtn_cl_div(nb, u, v);

   nir_def *z = nir_iand_imm(nb, ax, 0xffffe000);
   nir_def *e1 = vtn_cl_libclc_f32(
      b, "exp", nir_ffma(nb, nir_fneg(nb, z), z, nir_imm_float(nb, -0.5625f)));
   nir_def *e2 = vtn_cl_libclc_f32(
      b, "exp", nir_ffma(nb, nir_fsub(nb, z, ax), nir_fadd(nb, z, ax), q));
   return vtn_cl_div(nb, nir_fmul(nb, e1, e2), ax);
}

/* tgamma 的 32 位实现。
 *
 * g(t) = Γ(1 + t)，t ∈ [0, 1)，用 s = 2t - 1 的 12 次多项式逼近（最小二乘
 * 拟合，float 系数下求值误差约 1.2 ulp）。y = |x|，n = floor(y)，t = y - n
 * （精确），则 Γ(y) = g(t) * (y-1)(y-2)…(y-n+1)（y >= 1），Γ(y) = g(y) / y
 * （y < 1）。连乘用双 float（hi + lo，每步的舍入误差由 vtn_cl_mul_err
 * 精确求出），每个因子 y - k 都是精确值，几十个因子累积的舍入可以忽略。
 *
 * x < 0 用反射公式 Γ(x) = π / (sinpi(x) * y * Γ(y))，sinpi 取 libclc 的实现
 * （x 不是整数时误差约 2 ulp）。y > 30 时 Γ(y) 可能溢出而结果仍是规格化数，
 * 连乘的初值先乘 2^-64、最后乘回；y < 1 时分母可能小到次正规，先乘 2^24。
 * y >= 43 时结果小于最小次正规数，直接给带符号的 0。
 *
 * 在 PC 上按同一运算顺序做 float32 仿真（按 libclc 的 exp 与 sinpi 写法），
 * 与 double 的 Γ 比较：x > 0 最大 1.5 ulp，x < 0 最大 4.3 ulp，规范上限
 * 16 ulp。 */
static nir_def *
vtn_cl_tgamma_f32(struct vtn_builder *b, nir_def *x)
{
   /* g(t) 的系数，自变量 s = 2t - 1，最高次在前 */
   static const float gc[] = {
      0x1.f8e6ep-20f,   -0x1.6f46aep-18f, 0x1.5a452p-17f,   -0x1.06dd76p-15f,
      0x1.aa179ep-14f,  -0x1.38ce0cp-12f, 0x1.e00306p-11f,  -0x1.3d7aaep-9f,
      0x1.283c2ap-7f,   -0x1.b77b34p-7f,  0x1.a8c4dap-4f,   0x1.08ea8ap-6f,
      0x1.c5bf8ap-1f,
   };
   /* Γ(x) 舍入后仍有限的最大 x */
   const float max_arg = 0x1.18521ep+5f;
   /* π 的双 float 表示 */
   const float pi_hi = 0x1.921fb6p+1f;
   const float pi_lo = -0x1.777a5cp-24f;
   nir_builder *nb = &b->nb;
   const unsigned nc = x->num_components;

   nir_def *one = nir_imm_float(nb, 1.0f);
   nir_def *ax = nir_fabs(nb, x);
   nir_def *y = nir_fmin(nb, ax, nir_imm_float(nb, 43.0f));
   nir_def *n = nir_ffloor(nb, y);
   nir_def *t = nir_fsub(nb, y, n);
   nir_def *g = vtn_cl_horner(nb, nir_ffma_imm12(nb, t, 2.0, -1.0), gc,
                              ARRAY_SIZE(gc));

   nir_def *neg = nir_flt_imm(nb, x, 0.0);
   nir_def *ge1 = nir_fge_imm(nb, y, 1.0);
   nir_def *big = nir_iand(nb, neg, nir_fgt_imm(nb, y, 30.0));

   /* 连乘 g(t) * (y-1)(y-2)…(y-n+1)。OpenCL 内核在 vtn 里按非结构化控制流
    * 生成（goto），这里不能插入 NIR 循环，按 y 的上限 43 展开成 42 步：
    * k >= n 的分量乘 1（精确，不改变结果） */
   nir_def *hi = nir_fmul(nb, g, nir_bcsel(nb, big, nir_imm_float(nb, 0x1p-64f), one));
   nir_def *lo = nir_imm_zero(nb, nc, 32);
   for (unsigned k = 1; k < 43; k++) {
      nir_def *f = nir_bcsel(nb, nir_fgt_imm(nb, n, k), nir_fadd_imm(nb, y, -(double)k), one);
      nir_def *p = nir_fmul(nb, hi, f);
      lo = nir_ffma(nb, lo, f, vtn_cl_mul_err(nb, hi, f, p));
      hi = p;
   }
   nir_def *prod = nir_fadd(nb, hi, lo);

   /* x > 0：y < 1 时 Γ(y) = g / y，分母先乘 2^24 避免 rcp 溢出 */
   nir_def *pos_small =
      nir_fmul_imm(nb, vtn_cl_div(nb, g, nir_fmul_imm(nb, y, 0x1p24)), 0x1p24);
   nir_def *pos = nir_bcsel(nb, ge1, prod, pos_small);

   /* x < 0：分母 D = sinpi(x) * y * Γ(y)。y >= 1 时 y * Γ(y) 用双 float 乘、
    * 只舍入一次；y < 1 时 y * Γ(y) = g */
   nir_def *sp = vtn_cl_libclc_f32(b, "sinpi", x);
   nir_def *yp = nir_fmul(nb, y, hi);
   nir_def *yp_lo = nir_ffma(nb, y, lo, vtn_cl_mul_err(nb, hi, y, yp));
   nir_def *yg = nir_bcsel(nb, ge1, nir_fadd(nb, yp, yp_lo), prod);
   nir_def *small_scale = nir_bcsel(nb, ge1, one, nir_imm_float(nb, 0x1p24f));
   nir_def *d = nir_fmul(nb, yg, nir_fmul(nb, sp, small_scale));
   nir_def *r = nir_frcp(nb, d);
   nir_def *q = nir_fmul_imm(nb, r, pi_hi);
   nir_def *qe = nir_fadd_imm(nb, nir_ffma(nb, nir_fneg(nb, q), d,
                                           nir_imm_float(nb, pi_hi)), pi_lo);
   q = nir_ffma(nb, qe, r, q);
   nir_def *neg_res =
      nir_fmul(nb, q, nir_bcsel(nb, big, nir_imm_float(nb, 0x1p-64f), small_scale));

   nir_def *res = nir_bcsel(nb, neg, neg_res, pos);

   /* 特殊值，后写的优先 */
   nir_def *zero = nir_imm_float(nb, 0.0f);
   res = nir_bcsel(nb, nir_iand(nb, neg, nir_fge_imm(nb, ax, 43.0)),
                   nir_copysign(nb, zero, sp), res);
   res = nir_bcsel(nb, nir_fgt_imm(nb, x, max_arg),
                   nir_imm_float(nb, INFINITY), res);
   /* 负整数（含 -inf）是极点 */
   res = nir_bcsel(nb, nir_iand(nb, neg, nir_feq(nb, nir_ffloor(nb, x), x)),
                   nir_imm_float(nb, NAN), res);
   /* ±0：不支持次正规数的设备上次正规输入乘 2^24 后也是 0，一并按 ±0 处理 */
   res = nir_bcsel(nb, nir_feq_imm(nb, nir_fmul_imm(nb, ax, 0x1p24), 0.0),
                   nir_copysign(nb, nir_imm_float(nb, INFINITY), x), res);
   return nir_bcsel(nb, nir_fneu(nb, x, x), x, res);
}

static nir_def *
handle_special(struct vtn_builder *b, uint32_t opcode,
               unsigned num_srcs, nir_def **srcs, struct vtn_type **src_types,
               const struct vtn_type *dest_type)
{
   nir_builder *nb = &b->nb;
   enum OpenCLstd_Entrypoints cl_opcode = (enum OpenCLstd_Entrypoints)opcode;

   switch (cl_opcode) {
   case OpenCLstd_SAbs_diff:
     /* these works easier in direct NIR */
      return nir_iabs_diff(nb, srcs[0], srcs[1]);
   case OpenCLstd_UAbs_diff:
      return nir_uabs_diff(nb, srcs[0], srcs[1]);
   case OpenCLstd_Bitselect:
      return nir_bitselect(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_SMad_hi:
      return nir_imad_hi(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_UMad_hi:
      return nir_umad_hi(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_SMul24:
      return nir_imul24_relaxed(nb, srcs[0], srcs[1]);
   case OpenCLstd_UMul24:
      return nir_umul24_relaxed(nb, srcs[0], srcs[1]);
   case OpenCLstd_SMad24:
      return nir_iadd(nb, nir_imul24_relaxed(nb, srcs[0], srcs[1]), srcs[2]);
   case OpenCLstd_UMad24:
      return nir_umad24_relaxed(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_FClamp:
      return nir_fclamp(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_SClamp:
      return nir_iclamp(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_UClamp:
      return nir_uclamp(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_Copysign:
      return nir_copysign(nb, srcs[0], srcs[1]);
   case OpenCLstd_Cross:
      if (dest_type->length == 4)
         return nir_cross4(nb, srcs[0], srcs[1]);
      return nir_cross3(nb, srcs[0], srcs[1]);
   case OpenCLstd_Fdim:
      return nir_fdim(nb, srcs[0], srcs[1]);
   case OpenCLstd_Mad: {
      /* The spec says mad is
       *
       *    Implemented either as a correctly rounded fma or as a multiply
       *    followed by an add both of which are correctly rounded
       *
       * So lower to fmul+fadd if we have to, but fuse to an ffma if the backend
       * supports that. This can be significantly faster.
       */
      bool lower =
         ((nb->shader->options->lower_ffma16 && srcs[0]->bit_size == 16) ||
          (nb->shader->options->lower_ffma32 && srcs[0]->bit_size == 32) ||
          (nb->shader->options->lower_ffma64 && srcs[0]->bit_size == 64));

      const unsigned save_math_ctrl = nb->fp_math_ctrl;
      nir_def *res;

      nb->fp_math_ctrl |= nir_fp_exact;
      if (lower)
         res = nir_fmad(nb, srcs[0], srcs[1], srcs[2]);
      else
         res = nir_ffma(nb, srcs[0], srcs[1], srcs[2]);

      nb->fp_math_ctrl = save_math_ctrl;
      return res;
   }
   case OpenCLstd_Maxmag:
      return nir_maxmag(nb, srcs[0], srcs[1]);
   case OpenCLstd_Minmag:
      return nir_minmag(nb, srcs[0], srcs[1]);
   case OpenCLstd_Nan:
      return nir_nan(nb, srcs[0]);
   case OpenCLstd_Nextafter:
      return nir_nextafter(nb, srcs[0], srcs[1]);
   case OpenCLstd_Normalize:
      return nir_normalize(nb, srcs[0]);
   case OpenCLstd_Clz:
      return nir_clz_u(nb, srcs[0]);
   case OpenCLstd_Ctz:
      return nir_ctz_u(nb, srcs[0]);
   case OpenCLstd_Select:
      return nir_select(nb, srcs[0], srcs[1], srcs[2]);
   case OpenCLstd_S_Upsample:
   case OpenCLstd_U_Upsample:
      /* SPIR-V and CL have different defs for upsample, just implement in nir */
      return nir_upsample(nb, srcs[0], srcs[1]);
   case OpenCLstd_Native_exp:
      return nir_fexp(nb, srcs[0]);
   case OpenCLstd_Native_exp10:
      return nir_fexp2(nb, nir_fmul_imm(nb, srcs[0], log(10) / log(2)));
   case OpenCLstd_Native_log:
      return nir_flog(nb, srcs[0]);
   case OpenCLstd_Native_log10:
      return nir_fmul_imm(nb, nir_flog2(nb, srcs[0]), log(2) / log(10));
   case OpenCLstd_Native_tan:
      return nir_ftan(nb, srcs[0]);
   case OpenCLstd_Ldexp:
      if (nb->shader->options->lower_ldexp)
         break;
      return nir_ldexp(nb, srcs[0], srcs[1]);
   case OpenCLstd_Fma: {
      /* FIXME: the software implementation only supports fp32 for now. */
      if ((nb->shader->options->lower_ffma32 && srcs[0]->bit_size == 32) ||
          (nb->shader->options->lower_ffma16 && srcs[0]->bit_size == 16))
         break;

      /* OpenCL FMA is not allowed to be split. */
      const bool save_math_ctrl = nb->fp_math_ctrl;
      nb->fp_math_ctrl |= nir_fp_exact;
      nir_def *res = nir_ffma(nb, srcs[0], srcs[1], srcs[2]);
      nb->fp_math_ctrl = save_math_ctrl;
      return res;
   }
   case OpenCLstd_Rotate:
      return nir_urol(nb, srcs[0], nir_u2u32(nb, srcs[1]));
   case OpenCLstd_Tgamma: {
      /* 16、32 位改由本文件实现（16 位按 32 位算完再转回）；64 位仍用
       * libclc，本文件的实现只按 float 精度设计 */
      const unsigned bit_size = srcs[0]->bit_size;
      if (bit_size != 16 && bit_size != 32)
         break;

      const unsigned save_math_ctrl = nb->fp_math_ctrl;
      nb->fp_math_ctrl = nir_fp_exact | nir_fp_preserve_sz_inf_nan;
      nir_def *res = vtn_cl_tgamma_f32(b, nir_f2fN(nb, srcs[0], 32));
      res = nir_f2fN(nb, res, bit_size);
      nb->fp_math_ctrl = save_math_ctrl;
      return res;
   }
   default:
      break;
   }

   nir_def *ret = handle_clc_fn(b, opcode, num_srcs, srcs, src_types, dest_type);
   if (!ret)
      vtn_fail("No NIR equivalent");

   switch (cl_opcode) {
   case OpenCLstd_Sinpi:
   case OpenCLstd_Cospi:
   case OpenCLstd_Tanpi: {
      const unsigned save_math_ctrl = nb->fp_math_ctrl;
      nb->fp_math_ctrl = nir_fp_exact | nir_fp_preserve_sz_inf_nan;
      ret = vtn_cl_fix_pi_zero(nb, cl_opcode, srcs[0], ret);
      nb->fp_math_ctrl = save_math_ctrl;
      break;
   }
   case OpenCLstd_Erfc:
      /* 本文件只实现 32 位的 [1.25, 28)：其余区间 libclc 的误差在规范之内；16 位
       * 由 32 位结果转回，误差远小于 half 的 1 ulp；x >= 28 两者都给 0 */
      if (srcs[0]->bit_size == 32) {
         const unsigned save_math_ctrl = nb->fp_math_ctrl;
         nb->fp_math_ctrl = nir_fp_exact | nir_fp_preserve_sz_inf_nan;
         nir_def *x = srcs[0];
         nir_def *in_tail = nir_iand(nb, nir_fge_imm(nb, x, 1.25),
                                     nir_flt_imm(nb, x, 28.0));
         ret = nir_bcsel(nb, in_tail, vtn_cl_erfc_tail(b, x), ret);
         nb->fp_math_ctrl = save_math_ctrl;
      }
      break;
   default:
      break;
   }

   /* libclc's cbrt() implementation fails to flush subnormal numbers to zero
    * even when flush-to-zero is required. Manually flush its output.
    */
   if (opcode == OpenCLstd_Cbrt) {
      ret = nir_fcanonicalize(nb, ret);
   }

   return ret;
}

static nir_def *
handle_core(struct vtn_builder *b, uint32_t opcode,
            unsigned num_srcs, nir_def **srcs, struct vtn_type **src_types,
            const struct vtn_type *dest_type)
{
   nir_deref_instr *ret_deref = NULL;

   switch ((SpvOp)opcode) {
   case SpvOpGroupAsyncCopy: {
      /* Libclc doesn't include 3-component overloads of the async copy functions.
       * However, the CLC spec says:
       * async_work_group_copy and async_work_group_strided_copy for 3-component vector types
       * behave as async_work_group_copy and async_work_group_strided_copy respectively for 4-component
       * vector types
       */
      for (unsigned i = 0; i < num_srcs; ++i) {
         if (src_types[i]->base_type == vtn_base_type_pointer &&
             src_types[i]->pointed->base_type == vtn_base_type_vector &&
             src_types[i]->pointed->length == 3) {
            src_types[i] =
               get_pointer_type(b,
                                vtn_type_from_glsl(b, glsl_replace_vector_type(src_types[i]->pointed->type, 4)),
                                src_types[i]->storage_class);
         }
      }
      if (!call_mangled_function(b, "async_work_group_strided_copy", false, (1 << 1), num_srcs, src_types, dest_type, srcs, &ret_deref))
         return NULL;
      break;
   }
   case SpvOpGroupWaitEvents: {
      /* libclc and clang don't agree on the mangling of this function.
       * The libclc we have uses a __local pointer but clang gives us generic
       * pointers.  Fortunately, the whole function is just a barrier.
       */
      nir_barrier(&b->nb, .execution_scope = SCOPE_WORKGROUP,
                          .memory_scope = SCOPE_WORKGROUP,
                          .memory_semantics = NIR_MEMORY_ACQUIRE |
                                              NIR_MEMORY_RELEASE,
                          .memory_modes = nir_var_mem_shared |
                                          nir_var_mem_global);
      break;
   }
   default:
      return NULL;
   }

   return ret_deref ? nir_load_deref(&b->nb, ret_deref) : NULL;
}


static void
_handle_v_load_store(struct vtn_builder *b, enum OpenCLstd_Entrypoints opcode,
                     const uint32_t *w, unsigned count, bool load,
                     bool vec_aligned, nir_rounding_mode rounding)
{
   struct vtn_type *type;
   if (load)
      type = vtn_get_type(b, w[1]);
   else
      type = vtn_get_value_type(b, w[5]);
   unsigned a = load ? 0 : 1;

   enum glsl_base_type base_type = glsl_get_base_type(type->type);
   unsigned components = glsl_get_vector_elements(type->type);

   nir_def *offset = vtn_get_nir_ssa(b, w[5 + a]);
   struct vtn_value *p = vtn_value(b, w[6 + a], vtn_value_type_pointer);

   struct vtn_ssa_value *comps[NIR_MAX_VEC_COMPONENTS];
   nir_def *ncomps[NIR_MAX_VEC_COMPONENTS];

   nir_def *moffset = nir_imul_imm(&b->nb, offset,
      (vec_aligned && components == 3) ? 4 : components);
   nir_deref_instr *deref = vtn_pointer_to_deref(b, p->pointer);

   unsigned alignment = vec_aligned ? glsl_get_cl_alignment(type->type) :
                                      glsl_get_bit_size(type->type) / 8;
   enum glsl_base_type ptr_base_type =
      glsl_get_base_type(p->pointer->type->pointed->type);
   if (base_type != ptr_base_type) {
      vtn_fail_if(ptr_base_type != GLSL_TYPE_FLOAT16 ||
                  (base_type != GLSL_TYPE_FLOAT &&
                   base_type != GLSL_TYPE_DOUBLE),
                  "vload/vstore cannot do type conversion. "
                  "vload/vstore_half can only convert from half to other "
                  "floating-point types.");

      /* Above-computed alignment was for floats/doubles, not halves */
      alignment /= glsl_get_bit_size(type->type) / glsl_base_type_get_bit_size(ptr_base_type);
   }

   deref = nir_alignment_deref_cast(&b->nb, deref, alignment, 0);

   for (int i = 0; i < components; i++) {
      nir_def *coffset = nir_iadd_imm(&b->nb, moffset, i);
      nir_deref_instr *arr_deref = nir_build_deref_ptr_as_array(&b->nb, deref, coffset);

      if (load) {
         comps[i] = vtn_local_load(b, arr_deref, p->type->access,
                                   p->pointer->type->pointed);
         ncomps[i] = comps[i]->def;
         if (base_type != ptr_base_type) {
            assert(ptr_base_type == GLSL_TYPE_FLOAT16 &&
                   (base_type == GLSL_TYPE_FLOAT ||
                    base_type == GLSL_TYPE_DOUBLE));
            ncomps[i] = nir_f2fN(&b->nb, ncomps[i],
                                 glsl_base_type_get_bit_size(base_type));
         }
      } else {
         struct vtn_ssa_value *ssa = vtn_create_ssa_value(b, vtn_type_from_glsl(b, glsl_scalar_type(base_type)));
         struct vtn_ssa_value *val = vtn_ssa_value(b, w[5]);
         ssa->def = nir_channel(&b->nb, val->def, i);
         if (base_type != ptr_base_type) {
            assert(ptr_base_type == GLSL_TYPE_FLOAT16 &&
                   (base_type == GLSL_TYPE_FLOAT ||
                    base_type == GLSL_TYPE_DOUBLE));
            if (rounding == nir_rounding_mode_undef) {
               ssa->def = nir_f2f16(&b->nb, ssa->def);
            } else {
               ssa->def = nir_convert_alu_types(&b->nb, 16, ssa->def,
                                                nir_type_float | ssa->def->bit_size,
                                                nir_type_float16,
                                                rounding, false);
            }
         }
         vtn_local_store(b, ssa, arr_deref, p->type->access);
      }
   }
   if (load) {
      vtn_push_nir_ssa(b, w[2], nir_vec(&b->nb, ncomps, components));
   }
}

static void
vtn_handle_opencl_vload(struct vtn_builder *b, enum OpenCLstd_Entrypoints opcode,
                        const uint32_t *w, unsigned count)
{
   _handle_v_load_store(b, opcode, w, count, true,
                        opcode == OpenCLstd_Vloada_halfn,
                        nir_rounding_mode_undef);
}

static void
vtn_handle_opencl_vstore(struct vtn_builder *b, enum OpenCLstd_Entrypoints opcode,
                         const uint32_t *w, unsigned count)
{
   _handle_v_load_store(b, opcode, w, count, false,
                        opcode == OpenCLstd_Vstorea_halfn,
                        nir_rounding_mode_undef);
}

static void
vtn_handle_opencl_vstore_half_r(struct vtn_builder *b, enum OpenCLstd_Entrypoints opcode,
                                const uint32_t *w, unsigned count)
{
   _handle_v_load_store(b, opcode, w, count, false,
                        opcode == OpenCLstd_Vstorea_halfn_r,
                        vtn_rounding_mode_to_nir(b, w[8]));
}

static unsigned
vtn_add_printf_string(struct vtn_builder *b, uint32_t id, u_printf_info *info)
{
   nir_deref_instr *deref = vtn_nir_deref(b, id);

   while (deref->deref_type != nir_deref_type_var) {
      nir_scalar parent = nir_scalar_resolved(deref->parent.ssa, 0);
      if (!nir_def_is_deref(parent.def)) {
         deref = NULL;
         break;
      }
      vtn_assert(parent.comp == 0);
      deref = nir_def_as_deref(parent.def);
   }

   vtn_fail_if(deref == NULL || !nir_deref_mode_is(deref, nir_var_mem_constant),
               "Printf string argument must be a pointer to a constant variable");
   vtn_fail_if(deref->var->constant_initializer == NULL,
               "Printf string argument must have an initializer");
   vtn_fail_if(!glsl_type_is_array(deref->var->type),
               "Printf string must be an char array");
   const struct glsl_type *char_type = glsl_get_array_element(deref->var->type);
   vtn_fail_if(char_type != glsl_uint8_t_type() &&
               char_type != glsl_int8_t_type(),
               "Printf string must be an char array");

   nir_constant *c = deref->var->constant_initializer;
   assert(c->num_elements == glsl_get_length(deref->var->type));

   unsigned idx = info->string_size;
   info->strings = reralloc_size(b->shader, info->strings,
                                 idx + c->num_elements);
   info->string_size += c->num_elements;

   char *str = &info->strings[idx];
   bool found_null = false;
   for (unsigned i = 0; i < c->num_elements; i++) {
      memcpy((char *)str + i, c->elements[i]->values, 1);
      if (str[i] == '\0')
         found_null = true;
   }
   vtn_fail_if(!found_null, "Printf string must be null terminated");
   return idx;
}

/* printf is special because there are no limits on args */
static void
handle_printf(struct vtn_builder *b, uint32_t opcode,
              const uint32_t *w_src, unsigned num_srcs, const uint32_t *w_dest)
{
   if (!b->options->printf) {
      vtn_push_nir_ssa(b, w_dest[1], nir_imm_int(&b->nb, -1));
      return;
   }

   /* Step 1. extract the format string */

   /*
    * info_idx is 1-based to match clover/llvm
    * the backend indexes the info table at info_idx - 1.
    */
   b->shader->printf_info_count++;
   unsigned info_idx = b->shader->printf_info_count;

   b->shader->printf_info = reralloc(b->shader, b->shader->printf_info,
                                     u_printf_info, info_idx);
   u_printf_info *info = &b->shader->printf_info[info_idx - 1];

   info->strings = NULL;
   info->string_size = 0;

   vtn_add_printf_string(b, w_src[0], info);

   info->num_args = num_srcs - 1;
   info->arg_sizes = ralloc_array(b->shader, unsigned, info->num_args);

   /* Step 2, build an ad-hoc struct type out of the args */
   unsigned field_offset = 0;
   struct glsl_struct_field *fields =
      rzalloc_array(b, struct glsl_struct_field, num_srcs - 1);
   for (unsigned i = 1; i < num_srcs; ++i) {
      struct vtn_value *val = vtn_untyped_value(b, w_src[i]);
      struct vtn_type *src_type = val->type;
      fields[i - 1].type = src_type->type;
      fields[i - 1].name = ralloc_asprintf(b->shader, "arg_%u", i);
      field_offset = align(field_offset, 4);
      fields[i - 1].offset = field_offset;
      info->arg_sizes[i - 1] = glsl_get_cl_size(src_type->type);
      field_offset += glsl_get_cl_size(src_type->type);
   }
   const struct glsl_type *struct_type =
      glsl_struct_type(fields, num_srcs - 1, "printf", true);

   /* Step 3, create a variable of that type and populate its fields */
   nir_variable *var = nir_local_variable_create(b->nb.impl, struct_type, NULL);
   nir_deref_instr *deref_var = nir_build_deref_var(&b->nb, var);
   size_t fmt_pos = 0;
   for (unsigned i = 1; i < num_srcs; ++i) {
      nir_deref_instr *field_deref =
         nir_build_deref_struct(&b->nb, deref_var, i - 1);
      nir_def *field_src = vtn_ssa_value(b, w_src[i])->def;
      /* extract strings */
      fmt_pos = util_printf_next_spec_pos(info->strings, fmt_pos);
      if (fmt_pos != -1 && info->strings[fmt_pos] == 's') {
         unsigned idx = vtn_add_printf_string(b, w_src[i], info);
         nir_store_deref(&b->nb, field_deref,
                         nir_imm_intN_t(&b->nb, idx, field_src->bit_size),
                         ~0 /* write_mask */);
      } else
         nir_store_deref(&b->nb, field_deref, field_src, ~0);
   }

   /* Lastly, the actual intrinsic */
   nir_def *ret = nir_printf(&b->nb, &deref_var->def, .fmt_idx = info_idx);
   vtn_push_nir_ssa(b, w_dest[1], ret);

   b->nb.shader->info.uses_printf = true;
}

static nir_def *
handle_round(struct vtn_builder *b, uint32_t opcode,
             unsigned num_srcs, nir_def **srcs, struct vtn_type **src_types,
             const struct vtn_type *dest_type)
{
   nir_def *src = srcs[0];
   nir_builder *nb = &b->nb;
   nir_def *half = nir_imm_floatN_t(nb, 0.5, src->bit_size);
   nir_def *truncated = nir_ftrunc(nb, src);
   nir_def *remainder = nir_fsub(nb, src, truncated);

   return nir_bcsel(nb, nir_fge(nb, nir_fabs(nb, remainder), half),
                    nir_fadd(nb, truncated, nir_fsign(nb, src)), truncated);
}

static nir_def *
handle_shuffle(struct vtn_builder *b, uint32_t opcode,
               unsigned num_srcs, nir_def **srcs, struct vtn_type **src_types,
               const struct vtn_type *dest_type)
{
   struct nir_def *input = srcs[0];
   struct nir_def *mask = srcs[1];

   unsigned out_elems = dest_type->length;
   nir_def *outres[NIR_MAX_VEC_COMPONENTS];
   unsigned in_elems = input->num_components;
   if (mask->bit_size != 32)
      mask = nir_u2u32(&b->nb, mask);
   mask = nir_iand(&b->nb, mask, nir_imm_intN_t(&b->nb, in_elems - 1, mask->bit_size));
   for (unsigned i = 0; i < out_elems; i++)
      outres[i] = nir_vector_extract(&b->nb, input, nir_channel(&b->nb, mask, i));

   return nir_vec(&b->nb, outres, out_elems);
}

static nir_def *
handle_shuffle2(struct vtn_builder *b, uint32_t opcode,
                unsigned num_srcs, nir_def **srcs, struct vtn_type **src_types,
                const struct vtn_type *dest_type)
{
   struct nir_def *input0 = srcs[0];
   struct nir_def *input1 = srcs[1];
   struct nir_def *mask = srcs[2];

   unsigned out_elems = dest_type->length;
   nir_def *outres[NIR_MAX_VEC_COMPONENTS];
   unsigned in_elems = input0->num_components;
   unsigned total_mask = 2 * in_elems - 1;
   unsigned half_mask = in_elems - 1;
   if (mask->bit_size != 32)
      mask = nir_u2u32(&b->nb, mask);
   mask = nir_iand(&b->nb, mask, nir_imm_intN_t(&b->nb, total_mask, mask->bit_size));
   for (unsigned i = 0; i < out_elems; i++) {
      nir_def *this_mask = nir_channel(&b->nb, mask, i);
      nir_def *vmask = nir_iand(&b->nb, this_mask, nir_imm_intN_t(&b->nb, half_mask, mask->bit_size));
      nir_def *val0 = nir_vector_extract(&b->nb, input0, vmask);
      nir_def *val1 = nir_vector_extract(&b->nb, input1, vmask);
      nir_def *sel = nir_ilt_imm(&b->nb, this_mask, in_elems);
      outres[i] = nir_bcsel(&b->nb, sel, val0, val1);
   }
   return nir_vec(&b->nb, outres, out_elems);
}

bool
vtn_handle_opencl_instruction(struct vtn_builder *b, SpvOp ext_opcode,
                              const uint32_t *w, unsigned count)
{
   enum OpenCLstd_Entrypoints cl_opcode = (enum OpenCLstd_Entrypoints) ext_opcode;

   switch (cl_opcode) {
   case OpenCLstd_Fabs:
   case OpenCLstd_SAbs:
   case OpenCLstd_UAbs:
   case OpenCLstd_SAdd_sat:
   case OpenCLstd_UAdd_sat:
   case OpenCLstd_Ceil:
   case OpenCLstd_Floor:
   case OpenCLstd_Fmax:
   case OpenCLstd_SHadd:
   case OpenCLstd_UHadd:
   case OpenCLstd_SMax:
   case OpenCLstd_UMax:
   case OpenCLstd_Fmin:
   case OpenCLstd_SMin:
   case OpenCLstd_UMin:
   case OpenCLstd_Mix:
   case OpenCLstd_Native_cos:
   case OpenCLstd_Native_divide:
   case OpenCLstd_Native_exp2:
   case OpenCLstd_Native_log2:
   case OpenCLstd_Native_powr:
   case OpenCLstd_Native_recip:
   case OpenCLstd_Native_rsqrt:
   case OpenCLstd_Native_sin:
   case OpenCLstd_Native_sqrt:
   case OpenCLstd_SMul_hi:
   case OpenCLstd_UMul_hi:
   case OpenCLstd_Popcount:
   case OpenCLstd_SRhadd:
   case OpenCLstd_URhadd:
   case OpenCLstd_Rsqrt:
   case OpenCLstd_Sign:
   case OpenCLstd_Sqrt:
   case OpenCLstd_SSub_sat:
   case OpenCLstd_USub_sat:
   case OpenCLstd_Trunc:
   case OpenCLstd_Rint:
   case OpenCLstd_Half_divide:
   case OpenCLstd_Half_recip:
   case OpenCLstd_FMin_common:
   case OpenCLstd_FMax_common:
      handle_instr(b, ext_opcode, w + 5, count - 5, w + 1, handle_alu);
      return true;
   case OpenCLstd_SAbs_diff:
   case OpenCLstd_UAbs_diff:
   case OpenCLstd_SMad_hi:
   case OpenCLstd_UMad_hi:
   case OpenCLstd_SMad24:
   case OpenCLstd_UMad24:
   case OpenCLstd_SMul24:
   case OpenCLstd_UMul24:
   case OpenCLstd_Bitselect:
   case OpenCLstd_FClamp:
   case OpenCLstd_SClamp:
   case OpenCLstd_UClamp:
   case OpenCLstd_Copysign:
   case OpenCLstd_Cross:
   case OpenCLstd_Degrees:
   case OpenCLstd_Fdim:
   case OpenCLstd_Fma:
   case OpenCLstd_Distance:
   case OpenCLstd_Fast_distance:
   case OpenCLstd_Fast_length:
   case OpenCLstd_Fast_normalize:
   case OpenCLstd_Half_rsqrt:
   case OpenCLstd_Half_sqrt:
   case OpenCLstd_Length:
   case OpenCLstd_Mad:
   case OpenCLstd_Maxmag:
   case OpenCLstd_Minmag:
   case OpenCLstd_Nan:
   case OpenCLstd_Nextafter:
   case OpenCLstd_Normalize:
   case OpenCLstd_Radians:
   case OpenCLstd_Rotate:
   case OpenCLstd_Select:
   case OpenCLstd_Step:
   case OpenCLstd_Smoothstep:
   case OpenCLstd_S_Upsample:
   case OpenCLstd_U_Upsample:
   case OpenCLstd_Clz:
   case OpenCLstd_Ctz:
   case OpenCLstd_Native_exp:
   case OpenCLstd_Native_exp10:
   case OpenCLstd_Native_log:
   case OpenCLstd_Native_log10:
   case OpenCLstd_Acos:
   case OpenCLstd_Acosh:
   case OpenCLstd_Acospi:
   case OpenCLstd_Asin:
   case OpenCLstd_Asinh:
   case OpenCLstd_Asinpi:
   case OpenCLstd_Atan:
   case OpenCLstd_Atan2:
   case OpenCLstd_Atanh:
   case OpenCLstd_Atanpi:
   case OpenCLstd_Atan2pi:
   case OpenCLstd_Fract:
   case OpenCLstd_Frexp:
   case OpenCLstd_Exp:
   case OpenCLstd_Exp2:
   case OpenCLstd_Expm1:
   case OpenCLstd_Exp10:
   case OpenCLstd_Fmod:
   case OpenCLstd_Ilogb:
   case OpenCLstd_Log:
   case OpenCLstd_Log2:
   case OpenCLstd_Log10:
   case OpenCLstd_Log1p:
   case OpenCLstd_Logb:
   case OpenCLstd_Ldexp:
   case OpenCLstd_Cos:
   case OpenCLstd_Cosh:
   case OpenCLstd_Cospi:
   case OpenCLstd_Sin:
   case OpenCLstd_Sinh:
   case OpenCLstd_Sinpi:
   case OpenCLstd_Tan:
   case OpenCLstd_Tanh:
   case OpenCLstd_Tanpi:
   case OpenCLstd_Cbrt:
   case OpenCLstd_Erfc:
   case OpenCLstd_Erf:
   case OpenCLstd_Lgamma:
   case OpenCLstd_Lgamma_r:
   case OpenCLstd_Tgamma:
   case OpenCLstd_Pow:
   case OpenCLstd_Powr:
   case OpenCLstd_Pown:
   case OpenCLstd_Rootn:
   case OpenCLstd_Remainder:
   case OpenCLstd_Remquo:
   case OpenCLstd_Hypot:
   case OpenCLstd_Sincos:
   case OpenCLstd_Modf:
   case OpenCLstd_UMad_sat:
   case OpenCLstd_SMad_sat:
   case OpenCLstd_Native_tan:
   case OpenCLstd_Half_cos:
   case OpenCLstd_Half_exp:
   case OpenCLstd_Half_exp2:
   case OpenCLstd_Half_exp10:
   case OpenCLstd_Half_log:
   case OpenCLstd_Half_log2:
   case OpenCLstd_Half_log10:
   case OpenCLstd_Half_powr:
   case OpenCLstd_Half_sin:
   case OpenCLstd_Half_tan:
      handle_instr(b, ext_opcode, w + 5, count - 5, w + 1, handle_special);
      return true;
   case OpenCLstd_Vloadn:
   case OpenCLstd_Vload_half:
   case OpenCLstd_Vload_halfn:
   case OpenCLstd_Vloada_halfn:
      vtn_handle_opencl_vload(b, cl_opcode, w, count);
      return true;
   case OpenCLstd_Vstoren:
   case OpenCLstd_Vstore_half:
   case OpenCLstd_Vstore_halfn:
   case OpenCLstd_Vstorea_halfn:
      vtn_handle_opencl_vstore(b, cl_opcode, w, count);
      return true;
   case OpenCLstd_Vstore_half_r:
   case OpenCLstd_Vstore_halfn_r:
   case OpenCLstd_Vstorea_halfn_r:
      vtn_handle_opencl_vstore_half_r(b, cl_opcode, w, count);
      return true;
   case OpenCLstd_Shuffle:
      handle_instr(b, ext_opcode, w + 5, count - 5, w + 1, handle_shuffle);
      return true;
   case OpenCLstd_Shuffle2:
      handle_instr(b, ext_opcode, w + 5, count - 5, w + 1, handle_shuffle2);
      return true;
   case OpenCLstd_Round:
      handle_instr(b, ext_opcode, w + 5, count - 5, w + 1, handle_round);
      return true;
   case OpenCLstd_Printf:
      handle_printf(b, ext_opcode, w + 5, count - 5, w + 1);
      return true;
   case OpenCLstd_Prefetch:
      /* TODO maybe add a nir instruction for this? */
      return true;
   default:
      vtn_fail("unhandled opencl opc: %u\n", ext_opcode);
      return false;
   }
}

bool
vtn_handle_opencl_core_instruction(struct vtn_builder *b, SpvOp opcode,
                                   const uint32_t *w, unsigned count)
{
   switch (opcode) {
   case SpvOpGroupAsyncCopy:
      handle_instr(b, opcode, w + 4, count - 4, w + 1, handle_core);
      return true;
   case SpvOpGroupWaitEvents:
      handle_instr(b, opcode, w + 2, count - 2, NULL, handle_core);
      return true;
   default:
      return false;
   }
   return true;
}
