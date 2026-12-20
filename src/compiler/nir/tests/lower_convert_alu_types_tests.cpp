/*
 * SPDX-License-Identifier: MIT
 * 文档：UMC-CC-SM6
 */

#include <cmath>

#include "nir_test.h"

namespace {

/* 整数转半精度的降低：窄于 32 位的源在求最高位之前要先零扩展到 32 位，
 * ufind_msb 只接受 32 位与 64 位源。
 */
class nir_lower_convert_alu_types_test : public nir_test {
protected:
   nir_lower_convert_alu_types_test()
      : nir_test::nir_test("nir_lower_convert_alu_types_test")
   {
   }

   /* 建一次整数到半精度的转换，结果写进局部变量，便于常量折叠后读回。 */
   nir_intrinsic_instr *
   convert_to_f16(nir_alu_type src_type, uint64_t src_value,
                  nir_rounding_mode round)
   {
      nir_def *src = nir_imm_intN_t(b, src_value,
                                    nir_alu_type_get_type_size(src_type));
      nir_def *val = nir_convert_alu_types(b, 16, src, src_type,
                                           nir_type_float16, round, false);
      nir_variable *res =
         nir_local_variable_create(b->impl, glsl_float16_t_type(), "res");
      return nir_build_store_deref(b, &nir_build_deref_var(b, res)->def, val);
   }

   /* 降低全部转换并校验。expect_extend 为真时要求出现零扩展，
    * 为假时（源已是 32 位）要求不出现零扩展，即指令与改动前相同。
    */
   void lower_and_check(bool expect_extend)
   {
      nir_lower_convert_alu_types(b->shader, NULL);
      nir_validate_shader(b->shader, "after nir_lower_convert_alu_types");

      unsigned extends = 0;
      nir_foreach_block(block, b->impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);
            if (alu->op == nir_op_ufind_msb)
               EXPECT_GE(nir_src_bit_size(alu->src[0].src), 32u);
            if (alu->op == nir_op_u2u32)
               extends++;
         }
      }

      if (expect_extend)
         EXPECT_GT(extends, 0u);
      else
         EXPECT_EQ(extends, 0u);
   }

   /* 常量折叠后读回写入局部变量的值。 */
   double folded(nir_intrinsic_instr *store)
   {
      nir_opt_constant_folding(b->shader);
      EXPECT_TRUE(nir_src_is_const(store->src[1]));
      return nir_src_as_float(store->src[1]);
   }
};

TEST_F(nir_lower_convert_alu_types_test, u2f16_rtp)
{
   /* 10 不需要舍入；2049 向上舍入到 2050；16 位最大值向上舍入超出
    * 半精度的有限范围，得到正无穷。8 位源在半精度里都能精确表示。
    */
   nir_intrinsic_instr *ten =
      convert_to_f16(nir_type_uint16, 10, nir_rounding_mode_ru);
   nir_intrinsic_instr *odd =
      convert_to_f16(nir_type_uint16, 2049, nir_rounding_mode_ru);
   nir_intrinsic_instr *max =
      convert_to_f16(nir_type_uint16, 0xffff, nir_rounding_mode_ru);
   nir_intrinsic_instr *byte =
      convert_to_f16(nir_type_uint8, 0xff, nir_rounding_mode_ru);

   lower_and_check(true);

   EXPECT_FLOAT_EQ(folded(ten), 10.0f);
   EXPECT_FLOAT_EQ(folded(odd), 2050.0f);
   EXPECT_TRUE(std::isinf(folded(max)));
   EXPECT_FLOAT_EQ(folded(byte), 255.0f);
}

TEST_F(nir_lower_convert_alu_types_test, u2f16_rtn)
{
   nir_intrinsic_instr *ten =
      convert_to_f16(nir_type_uint16, 10, nir_rounding_mode_rd);
   nir_intrinsic_instr *odd =
      convert_to_f16(nir_type_uint16, 2049, nir_rounding_mode_rd);
   nir_intrinsic_instr *max =
      convert_to_f16(nir_type_uint16, 0xffff, nir_rounding_mode_rd);
   nir_intrinsic_instr *byte =
      convert_to_f16(nir_type_uint8, 0xff, nir_rounding_mode_rd);

   lower_and_check(true);

   EXPECT_FLOAT_EQ(folded(ten), 10.0f);
   EXPECT_FLOAT_EQ(folded(odd), 2048.0f);
   EXPECT_FLOAT_EQ(folded(max), 65504.0f);
   EXPECT_FLOAT_EQ(folded(byte), 255.0f);
}

TEST_F(nir_lower_convert_alu_types_test, u2f16_rtz)
{
   nir_intrinsic_instr *ten =
      convert_to_f16(nir_type_uint16, 10, nir_rounding_mode_rtz);
   nir_intrinsic_instr *odd =
      convert_to_f16(nir_type_uint16, 2049, nir_rounding_mode_rtz);
   nir_intrinsic_instr *max =
      convert_to_f16(nir_type_uint16, 0xffff, nir_rounding_mode_rtz);
   nir_intrinsic_instr *byte =
      convert_to_f16(nir_type_uint8, 0xff, nir_rounding_mode_rtz);

   lower_and_check(true);

   EXPECT_FLOAT_EQ(folded(ten), 10.0f);
   EXPECT_FLOAT_EQ(folded(odd), 2048.0f);
   EXPECT_FLOAT_EQ(folded(max), 65504.0f);
   EXPECT_FLOAT_EQ(folded(byte), 255.0f);
}

TEST_F(nir_lower_convert_alu_types_test, i2f16_rtp)
{
   /* 有符号源先取绝对值再按无符号求最高位，16 位的绝对值同样要扩展。 */
   nir_intrinsic_instr *positive =
      convert_to_f16(nir_type_int16, 2049, nir_rounding_mode_ru);
   nir_intrinsic_instr *negative =
      convert_to_f16(nir_type_int16, (uint64_t)(int64_t)-2049,
                     nir_rounding_mode_ru);

   lower_and_check(true);

   EXPECT_FLOAT_EQ(folded(positive), 2050.0f);
   EXPECT_FLOAT_EQ(folded(negative), -2048.0f);
}

TEST_F(nir_lower_convert_alu_types_test, u2f16_32bit_unchanged)
{
   /* 32 位源不需要扩展：降低后不出现 u2u32，结果与改动前相同。 */
   nir_intrinsic_instr *rtp =
      convert_to_f16(nir_type_uint32, 65504, nir_rounding_mode_ru);
   nir_intrinsic_instr *rtn =
      convert_to_f16(nir_type_uint32, 65504, nir_rounding_mode_rd);
   nir_intrinsic_instr *rtz =
      convert_to_f16(nir_type_uint32, 65504, nir_rounding_mode_rtz);

   lower_and_check(false);

   EXPECT_FLOAT_EQ(folded(rtp), 65504.0f);
   EXPECT_FLOAT_EQ(folded(rtn), 65504.0f);
   EXPECT_FLOAT_EQ(folded(rtz), 65504.0f);
}

} /* namespace */
