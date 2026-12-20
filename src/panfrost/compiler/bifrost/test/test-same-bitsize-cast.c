/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * Bifrost/Valhall 同位宽浮点/整数转换（f2f32(f32)、f2f16(f16)、i2i16(i16)、
 * u2u16(u16)）消除与指令选择兜底的单测。
 *
 * 复现 llama.cpp FLASH_ATTN_EXT（f32_f16_f16acc，Clamp=1, logit_softcap>0,
 * mask=0）上的真实缺陷：
 *
 * 1. bi_optimize_nir 在 nir_lower_pack 后仅跑单次 nir_opt_algebraic 时，多步
 *    代数重写 f2f32(bcsel(false, x@16, f2f16(y@32))) 只能走到中间态
 *    f2f32(y@32) 就结束；后续 nir_opt_algebraic_late 不含同位宽去壳规则，
 *    于是 32->32 的 nir_op_f2f32 存活到指令选择；
 * 2. bi_emit_alu 的 case nir_op_f2f32 此前漏判 src_sz == 32，无条件发射
 *    F16_TO_F32，把 32 位浮点的低 16 位尾数误当成 fp16 解码。
 *
 * 本单测同时核对编译后 NIR 中残留同位宽转换条数（验证不动点循环）以及
 * Valhall 反汇编中的 F16_TO_F32 / F32_TO_F16 条数（验证后端指令选择）。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma GCC diagnostic pop
#include "panfrost/compiler/pan_compiler.h"
#include "util/u_dynarray.h"

#define GPU_ID_V10 0xa8670005u

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

struct disasm_counts {
   unsigned f16_to_f32;
   unsigned f32_to_f16;
};

static void
scan_disasm(const char *name, const struct util_dynarray *bin, unsigned gpu_id,
            struct disasm_counts *out)
{
   memset(out, 0, sizeof(*out));

   FILE *fp = tmpfile();
   CHECK(fp != NULL, "%s: tmpfile failed", name);
   if (!fp)
      return;

   pan_disassemble(fp, bin->data, bin->size, gpu_id, false);
   rewind(fp);

   char line[512];
   while (fgets(line, sizeof(line), fp)) {
      const char *p = line;
      while (*p == ' ' || *p == '\t')
         p++;
      if (strncmp(p, "F16_TO_F32", 10) == 0)
         out->f16_to_f32++;
      else if (strncmp(p, "F32_TO_F16", 10) == 0 ||
               strncmp(p, "V2F32_TO_V2F16", 14) == 0)
         out->f32_to_f16++;
   }

   fclose(fp);
}

static unsigned
count_same_bitsize_casts(nir_shader *s)
{
   unsigned n = 0;
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;
            nir_alu_instr *alu = nir_instr_as_alu(instr);
            switch (alu->op) {
            case nir_op_f2f32:
            case nir_op_f2f16:
            case nir_op_f2f16_rtz:
            case nir_op_f2f16_rtne:
            case nir_op_i2i16:
            case nir_op_u2u16:
            case nir_op_i2i32:
            case nir_op_u2u32:
               if (alu->def.bit_size == nir_src_bit_size(alu->src[0].src))
                  n++;
               break;
            default:
               break;
            }
         }
      }
   }
   return n;
}

static void
compile_and_check(const char *name, nir_shader *s, unsigned want_f16_to_f32,
                  unsigned want_f32_to_f16)
{
   pan_preprocess_nir(s, GPU_ID_V10);
   pan_postprocess_nir(s, GPU_ID_V10);

   uint32_t fau_values[128];
   struct pan_compile_inputs inputs = {
      .gpu_id = GPU_ID_V10,
      .gpu_variant = 0,
   };
   inputs.fau_consts.max_amount = 64;
   inputs.fau_consts.offset = 0;
   inputs.fau_consts.values = fau_values;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size > 0, "%s: empty binary", name);

   unsigned same_casts = count_same_bitsize_casts(s);
   CHECK(same_casts == 0,
         "%s: %u same-bitsize cast(s) survived bi_optimize_nir, want 0", name,
         same_casts);

   struct disasm_counts d;
   scan_disasm(name, &binary, GPU_ID_V10, &d);
   CHECK(d.f16_to_f32 == want_f16_to_f32,
         "%s: %u F16_TO_F32 instruction(s), want %u", name, d.f16_to_f32,
         want_f16_to_f32);
   CHECK(d.f32_to_f16 == want_f32_to_f16,
         "%s: %u F32_TO_F16 instruction(s), want %u", name, d.f32_to_f16,
         want_f32_to_f16);

   printf("bifrost_same_bitsize_cast: %-38s same_casts=%u f16_to_f32=%u "
          "f32_to_f16=%u instrs=%u\n",
          name, same_casts, d.f16_to_f32, d.f32_to_f16,
          info.stats.valhall.instrs);

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

static nir_builder
new_cs(const char *name)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(10), "%s", name);
   b.shader->info.workgroup_size[0] = 4;
   b.shader->info.workgroup_size[1] = 4;
   b.shader->info.workgroup_size[2] = 1;
   return b;
}

/* 复现 FLASH_ATTN_EXT 触发链：
 * 构造 1x2 混杂布尔常量 (false, true) 驱动的 16x2 bcsel，仅消费分量 .x：
 * 在 bi_optimize_loop_nir 内 2 分量 bcsel 因条件混杂不会被 nir_opt_algebraic
 * 折叠；退出循环后 bi_optimize_nir 的 nir_opt_shrink_vectors 将其收缩为标量
 * bcsel (false, true).x, x16, f2f16(prod32)，随后 nir_opt_algebraic 在同一遍
 * 内先折成 f2f16(prod32) 再改写成同位宽 f2f32(prod32)。必须循环迭代消掉该
 * 同位宽 f2f32，且 bi_emit_alu 须兜底不发射 F16_TO_F32。 */
static void
test_pack_exposed_f2f32_roundtrip(void)
{
   nir_builder b = new_cs("shrink-exposed-f2f32");
   nir_def *in_addr = nir_imm_int64(&b, 0x100000);
   nir_def *out_addr = nir_imm_int64(&b, 0x200000);

   nir_def *x16 = nir_load_global(&b, 1, 16, in_addr, .align_mul = 2);
   nir_def *x16_b =
      nir_load_global(&b, 1, 16, nir_iadd_imm(&b, in_addr, 2), .align_mul = 2);
   nir_def *y32 =
      nir_load_global(&b, 1, 32, nir_iadd_imm(&b, in_addr, 4), .align_mul = 4);
   nir_def *scale =
      nir_load_global(&b, 1, 32, nir_iadd_imm(&b, in_addr, 8), .align_mul = 4);

   nir_const_value cv[2] = {{.b = false}, {.b = true}};
   nir_def *cond2 = nir_build_imm(&b, 2, 1, cv);

   /* 真实路径中 y32 为 32 位运算（fmul），经 f2f16 -> 16x2 bcsel -> .x -> f2f32 */
   nir_def *prod32 = nir_fmul(&b, y32, scale);
   nir_def *a2 = nir_vec2(&b, x16, x16_b);
   nir_def *b2 = nir_vec2(&b, nir_f2f16(&b, prod32), x16);
   nir_def *sel2 = nir_bcsel(&b, cond2, a2, b2);
   nir_def *res32 = nir_f2f32(&b, nir_channel(&b, sel2, 0));

   nir_store_global(&b, res32, out_addr, .align_mul = 4, .write_mask = 1);
   compile_and_check("shrink-exposed f2f32(bcsel(false,f2f16))", b.shader, 0, 0);
}

/* 与真实 FLASH_ATTN_EXT block[220]->block[222] 逐指令一致的形状：
 * 16x2 bcsel 经 nir_opt_shrink_vectors 缩成无 mov 间隔的标量 bcsel，
 * 使单次 nir_opt_algebraic 连续两步产出 32->32 同位宽 f2f32(prod32)。
 * 若缺少层 1 不动点循环，same_casts > 0 必红；若同时缺少层 2 兜底，
 * 反汇编必多出 1 条幽灵 F16_TO_F32。 */
static void
test_direct_same_bitsize_f2f32(void)
{
   nir_builder b = new_cs("direct-same-bitsize-f2f32");
   nir_def *in_addr = nir_imm_int64(&b, 0x100000);
   nir_def *out_addr = nir_imm_int64(&b, 0x200000);

   nir_def *x16 = nir_load_global(&b, 1, 16, in_addr, .align_mul = 2);
   nir_def *y32 =
      nir_load_global(&b, 1, 32, nir_iadd_imm(&b, in_addr, 4), .align_mul = 4);
   nir_def *scale =
      nir_load_global(&b, 1, 32, nir_iadd_imm(&b, in_addr, 8), .align_mul = 4);

   /* 经 nir_pack_32_2x16 / load_const 混杂条件构造：先让 bcsel 挂 16 位
    * 向量运算，shrink 后仅保留标量 f2f32(bcsel(false, x16, f2f16(prod32))) */
   nir_const_value cv[2] = {{.b = false}, {.b = true}};
   nir_def *cond2 = nir_build_imm(&b, 2, 1, cv);
   nir_def *prod32 = nir_fmul(&b, y32, scale);
   nir_def *h_prod = nir_f2f16(&b, prod32);

   /* 直接在 ALU 源上带 swizzle .x，与 block[220] L1617 相同，不插 mov */
   nir_alu_instr *sel = nir_alu_instr_create(b.shader, nir_op_bcsel);
   sel->src[0].src = nir_src_for_ssa(cond2);
   sel->src[0].swizzle[0] = 0;
   sel->src[1].src = nir_src_for_ssa(x16);
   sel->src[2].src = nir_src_for_ssa(h_prod);
   nir_def_init(&sel->instr, &sel->def, 1, 16);
   nir_builder_instr_insert(&b, &sel->instr);

   /* 用不同位宽的 32 位运算消费 .y，既防止 cond2 被提前标量化，
    * 又避免 sel 被 nir_opt_vectorize 合并回 16x2 向量。 */
   nir_def *y_flag = nir_b2i32(&b, nir_channel(&b, cond2, 1));

   nir_def *res32 = nir_f2f32(&b, &sel->def);
   nir_store_global(&b, res32, out_addr, .align_mul = 4, .write_mask = 1);
   nir_store_global(&b, y_flag, nir_iadd_imm(&b, out_addr, 4),
                    .align_mul = 4, .write_mask = 1);
   compile_and_check("direct bcsel(const2.x) -> f2f32(f32)", b.shader, 0, 0);
}

/* 对照：真正的 fp16 -> fp32 转换必须保留 1 条 F16_TO_F32 */
static void
test_real_f16_to_f32_kept(void)
{
   nir_builder b = new_cs("real-f16-to-f32");
   nir_def *in_addr = nir_imm_int64(&b, 0x100000);
   nir_def *out_addr = nir_imm_int64(&b, 0x200000);

   nir_def *h16 = nir_load_global(&b, 1, 16, in_addr, .align_mul = 2);
   nir_def *res32 = nir_f2f32(&b, h16);

   nir_store_global(&b, res32, out_addr, .align_mul = 4, .write_mask = 1);
   compile_and_check("real f16 -> f32 conversion kept", b.shader, 1, 0);
}

/* 反向链路：16x2 bcsel 收缩暴露出的 f2f16(f2f32(h16)) 同样不能残留同位宽转换 */
static void
test_pack_exposed_f2f16_roundtrip(void)
{
   nir_builder b = new_cs("shrink-exposed-f2f16");
   nir_def *in_addr = nir_imm_int64(&b, 0x100000);
   nir_def *out_addr = nir_imm_int64(&b, 0x200000);

   nir_def *h16 = nir_load_global(&b, 1, 16, in_addr, .align_mul = 2);
   nir_def *h16_b =
      nir_load_global(&b, 1, 16, nir_iadd_imm(&b, in_addr, 2), .align_mul = 2);

   nir_const_value cv[2] = {{.b = false}, {.b = true}};
   nir_def *cond2 = nir_build_imm(&b, 2, 1, cv);

   nir_def *sel2 = nir_bcsel(&b, cond2, nir_vec2(&b, h16_b, h16),
                             nir_vec2(&b, h16, h16_b));
   nir_def *res16 = nir_f2f16(&b, nir_f2f32(&b, nir_channel(&b, sel2, 0)));

   nir_store_global(&b, res16, out_addr, .align_mul = 2, .write_mask = 1);
   compile_and_check("shrink-exposed f2f16(f2f32(bcsel))", b.shader, 0, 0);
}

/* 直接构造显式同位宽转换（f2f32@32、f2f16@16、i2i16@16、u2u16@16），
 * 验证全程不触发断言也不发射误转换指令 */
static void
test_explicit_same_bitsize_casts(void)
{
   nir_builder b = new_cs("explicit-same-bitsize");
   nir_def *in_addr = nir_imm_int64(&b, 0x100000);
   nir_def *out_addr = nir_imm_int64(&b, 0x200000);

   nir_def *f32 = nir_load_global(&b, 1, 32, in_addr, .align_mul = 4);
   nir_def *h16 =
      nir_load_global(&b, 2, 16, nir_iadd_imm(&b, in_addr, 4), .align_mul = 4);

   nir_def *f32_id = nir_f2f32(&b, f32);
   nir_def *h16_id = nir_f2f16(&b, h16);
   nir_def *i16_id = nir_i2i16(&b, h16_id);
   nir_def *u16_id = nir_u2u16(&b, i16_id);

   nir_store_global(&b, f32_id, out_addr, .align_mul = 4, .write_mask = 1);
   nir_store_global(&b, u16_id, nir_iadd_imm(&b, out_addr, 4), .align_mul = 4,
                    .write_mask = 3);
   compile_and_check("explicit f2f32/f2f16/i2i16/u2u16 noop", b.shader, 0, 0);
}

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   glsl_type_singleton_init_or_ref();

   test_pack_exposed_f2f32_roundtrip();
   test_direct_same_bitsize_f2f32();
   test_real_f16_to_f32_kept();
   test_pack_exposed_f2f16_roundtrip();
   test_explicit_same_bitsize_casts();

   glsl_type_singleton_decref();

   if (failures) {
      printf("bifrost_same_bitsize_cast: %d check(s) failed\n", failures);
      return 1;
   }

   printf("bifrost_same_bitsize_cast: all checks passed\n");
   return 0;
}
