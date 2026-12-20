/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 主机单测用的 NIR 子组执行器，接口与范围见 panvk_nir_simt.h。
 *
 * 每个 SSA 值按线程存一份：lanes × 分量数个 nir_const_value。指令按程序次序
 * 对所有线程各执行一次，所以洗牌读到的是源值在被读线程里已经算好的结果，读写
 * 内存按程序次序生效，与一个子组同步执行直线代码时相同。
 */
// 文档：VK-CMD-CMAT

#include "panvk_nir_simt.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/nir/nir_constant_expressions.h"

struct simt_state {
   unsigned lanes;
   struct panvk_simt_buffer *bufs;
   unsigned buf_count;
   unsigned exec_mode; /* float_controls_execution_mode，传给 ALU 求值 */
   nir_const_value **vals; /* 按 SSA 号；每项 lanes × 分量数 */
   char *err;
   size_t err_size;
};

static bool
simt_fail(struct simt_state *s, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(s->err, s->err_size, fmt, ap);
   va_end(ap);
   return false;
}

/* 目的值的存储，第一次写时分配。主机内存不足时单测无法继续，直接退出。 */
static nir_const_value *
simt_def(struct simt_state *s, nir_def *def)
{
   if (s->vals[def->index] == NULL) {
      s->vals[def->index] =
         calloc((size_t)s->lanes * def->num_components, sizeof(nir_const_value));
      if (s->vals[def->index] == NULL) {
         fprintf(stderr, "panvk_simt_run: host allocation failed for %%%u (%u lanes x %u components)\n",
                 def->index, s->lanes, def->num_components);
         abort();
      }
   }
   return s->vals[def->index];
}

/* 源值；直线代码里源一定先于使用者执行，取不到说明执行器漏了某种指令。 */
static const nir_const_value *
simt_src(struct simt_state *s, nir_src src)
{
   return s->vals[src.ssa->index];
}

/* 地址区间 [addr, addr + bytes) 所在的缓冲与缓冲内的偏移。 */
static uint8_t *
simt_mem(struct simt_state *s, uint64_t addr, unsigned bytes)
{
   for (unsigned i = 0; i < s->buf_count; i++) {
      const struct panvk_simt_buffer *buf = &s->bufs[i];
      if (addr >= buf->addr && addr - buf->addr <= buf->size &&
          bytes <= buf->size - (addr - buf->addr))
         return buf->data + (addr - buf->addr);
   }
   return NULL;
}

static bool
simt_alu(struct simt_state *s, nir_alu_instr *alu)
{
   const nir_op_info *info = &nir_op_infos[alu->op];
   const unsigned nc = alu->def.num_components;

   /* 求值的位宽取法与 nir_opt_constant_folding 相同：先看无定长的输出，再看无
    * 定长的输入，全部定长时随便给一个合法值。 */
   unsigned bit_size = 0;
   if (!nir_alu_type_get_type_size(info->output_type))
      bit_size = alu->def.bit_size;
   for (unsigned i = 0; i < info->num_inputs; i++) {
      if (bit_size == 0 && !nir_alu_type_get_type_size(info->input_types[i]))
         bit_size = alu->src[i].src.ssa->bit_size;
      if (simt_src(s, alu->src[i].src) == NULL)
         return simt_fail(s, "%s reads %%%u before it is defined", info->name,
                          alu->src[i].src.ssa->index);
   }
   if (bit_size == 0)
      bit_size = 32;

   nir_const_value *dst = simt_def(s, &alu->def);
   for (unsigned lane = 0; lane < s->lanes; lane++) {
      nir_const_value src[NIR_ALU_MAX_INPUTS][NIR_MAX_VEC_COMPONENTS];
      nir_const_value *srcs[NIR_ALU_MAX_INPUTS];

      for (unsigned i = 0; i < info->num_inputs; i++) {
         const nir_const_value *v = simt_src(s, alu->src[i].src);
         const unsigned src_nc = alu->src[i].src.ssa->num_components;
         for (unsigned c = 0; c < nir_ssa_alu_instr_src_components(alu, i); c++)
            src[i][c] = v[lane * src_nc + alu->src[i].swizzle[c]];
         srcs[i] = src[i];
      }

      nir_const_value out[NIR_MAX_VEC_COMPONENTS];
      memset(out, 0, sizeof(out));
      nir_eval_const_opcode(alu->op, out, NULL, nc, bit_size, srcs,
                            s->exec_mode);
      memcpy(&dst[lane * nc], out, nc * sizeof(nir_const_value));
   }
   return true;
}

static bool
simt_intrinsic(struct simt_state *s, nir_intrinsic_instr *intr)
{
   const char *name = nir_intrinsic_infos[intr->intrinsic].name;

   for (unsigned i = 0; i < nir_intrinsic_infos[intr->intrinsic].num_srcs; i++) {
      if (simt_src(s, intr->src[i]) == NULL)
         return simt_fail(s, "%s reads %%%u before it is defined", name,
                          intr->src[i].ssa->index);
   }

   switch (intr->intrinsic) {
   case nir_intrinsic_load_subgroup_invocation:
   case nir_intrinsic_load_local_invocation_index: {
      /* 一个工作组就是一个子组，两者相同。 */
      nir_const_value *dst = simt_def(s, &intr->def);
      for (unsigned lane = 0; lane < s->lanes; lane++)
         dst[lane] = nir_const_value_for_uint(lane, intr->def.bit_size);
      return true;
   }

   case nir_intrinsic_load_subgroup_size: {
      nir_const_value *dst = simt_def(s, &intr->def);
      for (unsigned lane = 0; lane < s->lanes; lane++)
         dst[lane] = nir_const_value_for_uint(s->lanes, intr->def.bit_size);
      return true;
   }

   case nir_intrinsic_shuffle: {
      const nir_const_value *val = simt_src(s, intr->src[0]);
      const nir_const_value *idx = simt_src(s, intr->src[1]);
      const unsigned nc = intr->def.num_components;
      nir_const_value *dst = simt_def(s, &intr->def);
      for (unsigned lane = 0; lane < s->lanes; lane++) {
         const uint64_t from =
            nir_const_value_as_uint(idx[lane], intr->src[1].ssa->bit_size);
         /* 子组外的线程号在硬件上结果未定义；模拟算出的线程号都应在子组内。 */
         if (from >= s->lanes)
            return simt_fail(s, "shuffle in lane %u reads lane %" PRIu64
                             ", outside the %u-lane subgroup",
                             lane, from, s->lanes);
         memcpy(&dst[lane * nc], &val[from * nc], nc * sizeof(nir_const_value));
      }
      return true;
   }

   case nir_intrinsic_load_global:
   case nir_intrinsic_load_global_constant: {
      const nir_const_value *addr = simt_src(s, intr->src[0]);
      const unsigned nc = intr->def.num_components;
      const unsigned elem = intr->def.bit_size / 8;
      nir_const_value *dst = simt_def(s, &intr->def);
      for (unsigned lane = 0; lane < s->lanes; lane++) {
         const uint64_t a = nir_const_value_as_uint(addr[lane], 64);
         const uint8_t *p = simt_mem(s, a, nc * elem);
         if (p == NULL)
            return simt_fail(s, "%s in lane %u reads %u byte(s) at 0x%" PRIx64
                             ", outside every buffer", name, lane, nc * elem, a);
         for (unsigned c = 0; c < nc; c++) {
            uint64_t v = 0;
            memcpy(&v, p + c * elem, elem); /* 主机与 Mali 都是小端 */
            dst[lane * nc + c] = nir_const_value_for_raw_uint(v, intr->def.bit_size);
         }
      }
      return true;
   }

   case nir_intrinsic_store_global: {
      const nir_const_value *val = simt_src(s, intr->src[0]);
      const nir_const_value *addr = simt_src(s, intr->src[1]);
      const unsigned nc = intr->src[0].ssa->num_components;
      const unsigned bits = intr->src[0].ssa->bit_size;
      const unsigned elem = bits / 8;
      const unsigned mask = nir_intrinsic_write_mask(intr);
      for (unsigned lane = 0; lane < s->lanes; lane++) {
         const uint64_t a = nir_const_value_as_uint(addr[lane], 64);
         uint8_t *p = simt_mem(s, a, nc * elem);
         if (p == NULL)
            return simt_fail(s, "store_global in lane %u writes %u byte(s) at 0x%" PRIx64
                             ", outside every buffer", lane, nc * elem, a);
         for (unsigned c = 0; c < nc; c++) {
            if (!(mask & (1u << c)))
               continue;
            const uint64_t v = nir_const_value_as_uint(val[lane * nc + c], bits);
            memcpy(p + c * elem, &v, elem);
         }
      }
      return true;
   }

   default:
      return simt_fail(s, "unsupported intrinsic %s", name);
   }
}

static bool
simt_instr(struct simt_state *s, nir_instr *instr)
{
   switch (instr->type) {
   case nir_instr_type_alu:
      return simt_alu(s, nir_instr_as_alu(instr));

   case nir_instr_type_intrinsic:
      return simt_intrinsic(s, nir_instr_as_intrinsic(instr));

   case nir_instr_type_load_const: {
      nir_load_const_instr *lc = nir_instr_as_load_const(instr);
      const unsigned nc = lc->def.num_components;
      nir_const_value *dst = simt_def(s, &lc->def);
      for (unsigned lane = 0; lane < s->lanes; lane++)
         memcpy(&dst[lane * nc], lc->value, nc * sizeof(nir_const_value));
      return true;
   }

   case nir_instr_type_undef:
      /* 未定义值取 0；calloc 已经清零。 */
      simt_def(s, &nir_instr_as_undef(instr)->def);
      return true;

   default:
      return simt_fail(s, "unsupported instruction type %u", (unsigned)instr->type);
   }
}

bool
panvk_simt_run(nir_shader *nir, unsigned lanes,
               struct panvk_simt_buffer *bufs, unsigned buf_count,
               char *err, size_t err_size)
{
   struct simt_state s = {
      .lanes = lanes,
      .bufs = bufs,
      .buf_count = buf_count,
      .exec_mode = nir->info.float_controls_execution_mode,
      .err = err,
      .err_size = err_size,
   };
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);

   err[0] = '\0';
   if (impl == NULL)
      return simt_fail(&s, "the shader has no entry point");

   /* 直线代码的函数体只有一个基本块；有 if 或循环时函数体里还有别的控制流节点。 */
   if (exec_list_length(&impl->body) != 1)
      return simt_fail(&s, "the entry point has %u control-flow nodes; only "
                       "straight-line code (one block) is supported",
                       exec_list_length(&impl->body));

   nir_index_ssa_defs(impl);
   s.vals = calloc(impl->ssa_alloc, sizeof(*s.vals));
   if (s.vals == NULL)
      return simt_fail(&s, "host allocation failed for %u SSA values",
                       impl->ssa_alloc);

   bool ok = true;
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         ok = simt_instr(&s, instr);
         if (!ok)
            break;
      }
      if (!ok)
         break;
   }

   for (unsigned i = 0; i < impl->ssa_alloc; i++)
      free(s.vals[i]);
   free(s.vals);
   return ok;
}
