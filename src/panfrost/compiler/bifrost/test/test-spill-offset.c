/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * Valhall 线程栈溢出偏移（含超过 32 KB 的偏移）的单测。
 *
 * Valhall 的 LOAD/STORE 立即数偏移是 16 位有符号整数，只能编码
 * [0, 0x7fff]。偏移不小于 0x8000 时，bi_load_tl / bi_store_tl 改为用
 * IADD_IMM.i32 把偏移加到 thread_local_pointer 低 32 位，再用
 * ICMP_OR.u32.lt.i1 比较新低字与原低字取无符号进位（0 或 1），加到
 * thread_local_pointer 高 32 位，配成偶数对齐的 64 位寄存器对后以
 * byte_offset = 0 访存，避免 TLS 池跨 4 GiB 边界时高字缺进位。
 *
 * 覆盖：
 *   1. 直接造偏移 0x7ff0、0x8000、0x9800、0x10000 的溢出存与取（32/64/128 位），
 *      经完整寄存器分配、流控与 bi_pack_valhall 打包，逐条核对生成的指令、
 *      操作数连接与打包后的机器码位域；
 *   2. 对实际发出的 post-RA IR 指令与打包后的 64 位 Valhall 机器码做语义求值，
 *      验证 tls_ptr = 0x00000001_FFFFF000 + 0x9800 -> 0x00000002_00008800
 *      以及边界进位/不进位情形；
 *   3. 在 tls_size = 0x7ff0 / 0x8000 / 0x10000 下触发 SSA 预溢出与线程栈 phi
 *      出 SSA，用 bi_spill_check 自检并打包成 Valhall 二进制；
 *   4. 在 tls_size = 0x7ff0 / 0x8000 / 0x10000 下触发 LCRA 逐次溢出，用
 *      bi_spill_check 自检并打包成 Valhall 二进制；
 *   5. 覆盖 bi_handle_segment（Valhall TLS 与 WLS 段地址计算）：非常量动态偏移、
 *      >= 0x8000 大常量偏移与 int16 常量快路径，在 post-RA IR 与打包机器码上
 *      双路求值 0xFFFFF000 + 0x9800 进位、不进位与 0 偏移等边界；
 *   6. Bifrost（arch = 7）在三种偏移与 bi_handle_segment 下写法保持不变。
 */
// 文档：UMC-CC-COMP

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/set.h"
#include "util/u_dynarray.h"
#include "bi_builder.h"
#include "bi_test.h"
#include "compiler.h"
#include "va_compiler.h"
#include "valhall_enums.h"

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

static bi_index
va_zero_fau(void)
{
   return bi_fau(BIR_FAU_IMMEDIATE | 0, false);
}

static bool
is_va_zero_fau(bi_index idx)
{
   return idx.type == BI_INDEX_FAU && idx.value == (BIR_FAU_IMMEDIATE | 0) &&
          idx.offset == 0;
}

static bool
is_seg_ptr(bi_index idx, enum bir_fau fau, unsigned half)
{
   return idx.type == BI_INDEX_FAU && idx.value == fau && idx.offset == half;
}

static bool
is_tls_ptr(bi_index idx, unsigned half)
{
   return is_seg_ptr(idx, BIR_FAU_TLS_PTR, half);
}

static bool
is_reg_eq(bi_index idx, unsigned reg)
{
   return idx.type == BI_INDEX_REGISTER && idx.value == reg;
}

static bool
instr_writes_reg(const bi_instr *I, unsigned reg)
{
   bi_foreach_dest(I, d) {
      if (I->dest[d].type != BI_INDEX_REGISTER)
         continue;
      const unsigned n = bi_count_write_registers(I, d);
      if (reg >= I->dest[d].value && reg < I->dest[d].value + n)
         return true;
   }
   return false;
}

static bi_builder *
valhall_builder(void *memctx, unsigned tls_size)
{
   bi_builder *b = bit_builder(memctx);
   bi_context *ctx = b->shader;

   ctx->arch = 10;
   ctx->stage = MESA_SHADER_COMPUTE;
   ctx->info.tls_size = tls_size;
   return b;
}

static void
init_dom_frontiers(bi_context *ctx)
{
   bi_foreach_block(ctx, block)
      _mesa_pointer_set_init(&block->dom_frontier, ctx);
}

/* 走完 Valhall 后端的分配、流控与二进制打包，返回打包出的指令条数 */
static unsigned
allocate_and_pack_valhall(bi_context *ctx, const struct bi_alloc_config *cfg,
                          struct util_dynarray *binary, const char *name)
{
   init_dom_frontiers(ctx);

   bool ok = bi_register_allocate(ctx, cfg, UINT64_MAX);
   CHECK(ok, "%s: bi_register_allocate failed", name);
   if (!ok)
      return 0;

   bi_opt_control_flow(ctx);
   va_assign_slots(ctx);
   va_insert_flow_control_nops(ctx);
   va_merge_flow(ctx);
   va_mark_last(ctx);

   bi_pack_valhall(ctx, binary);
   CHECK(binary->size > 0 && (binary->size % 8) == 0,
         "%s: invalid Valhall binary size %u", name, binary->size);
   return binary->size / 8;
}

static bool
is_tl_load_op(enum bi_opcode op)
{
   switch (op) {
   case BI_OPCODE_LOAD_I32:
   case BI_OPCODE_LOAD_I64:
   case BI_OPCODE_LOAD_I96:
   case BI_OPCODE_LOAD_I128:
      return true;
   default:
      return false;
   }
}

static bool
is_tl_store_op(enum bi_opcode op)
{
   switch (op) {
   case BI_OPCODE_STORE_I32:
   case BI_OPCODE_STORE_I64:
   case BI_OPCODE_STORE_I96:
   case BI_OPCODE_STORE_I128:
      return true;
   default:
      return false;
   }
}

/*
 * 精简 Valhall 地址序列求值器（主机没有现成的 Valhall ISA 解释器）：
 * 给定实际发出的 post-RA IR 指令或打包后的 64 位 Valhall 机器码序列，
 * 按指令语义在给定 64 位段基址（tls_ptr / wls_ptr）与初值寄存器上执行地址计算，
 * 返回最终 64 位有效地址。
 */
static bool
eval_ir_src(bi_index idx, const uint32_t regs[64], uint64_t tls_ptr,
            uint64_t wls_ptr, uint32_t *out)
{
   if (idx.type == BI_INDEX_REGISTER && idx.value < 64) {
      *out = regs[idx.value];
      return true;
   }
   if (is_seg_ptr(idx, BIR_FAU_TLS_PTR, 0)) {
      *out = (uint32_t)tls_ptr;
      return true;
   }
   if (is_seg_ptr(idx, BIR_FAU_TLS_PTR, 1)) {
      *out = (uint32_t)(tls_ptr >> 32);
      return true;
   }
   if (is_seg_ptr(idx, BIR_FAU_WLS_PTR, 0)) {
      *out = (uint32_t)wls_ptr;
      return true;
   }
   if (is_seg_ptr(idx, BIR_FAU_WLS_PTR, 1)) {
      *out = (uint32_t)(wls_ptr >> 32);
      return true;
   }
   if (is_va_zero_fau(idx)) {
      *out = 0;
      return true;
   }
   return false;
}

static bool
eval_cmp_u32(unsigned cmpf, uint32_t a, uint32_t b, bool *out)
{
   switch (cmpf) {
   case BI_CMPF_EQ:
      *out = (a == b);
      return true;
   case BI_CMPF_GT:
      *out = (a > b);
      return true;
   case BI_CMPF_GE:
      *out = (a >= b);
      return true;
   case BI_CMPF_NE:
      *out = (a != b);
      return true;
   case BI_CMPF_LT:
      *out = (a < b);
      return true;
   case BI_CMPF_LE:
      *out = (a <= b);
      return true;
   default:
      return false;
   }
}

static bool
eval_ir_addr_seq_ex(const bi_instr *const *seq, unsigned count,
                    const uint32_t *init_regs, unsigned lo_reg, unsigned hi_reg,
                    int16_t byte_offset, uint64_t tls_ptr, uint64_t wls_ptr,
                    uint64_t *addr_out)
{
   uint32_t regs[64];
   if (init_regs)
      memcpy(regs, init_regs, sizeof(regs));
   else
      memset(regs, 0xA5, sizeof(regs));

   for (unsigned k = 0; k < count; ++k) {
      const bi_instr *P = seq[k];
      if (P->op == BI_OPCODE_NOP)
         continue;
      if (P->nr_dests == 0 || P->dest[0].type != BI_INDEX_REGISTER ||
          P->dest[0].value >= 64)
         return false;

      const unsigned dst = P->dest[0].value;
      uint32_t a = 0, b = 0, c = 0;

      switch (P->op) {
      case BI_OPCODE_MOV_I32:
         if (!eval_ir_src(P->src[0], regs, tls_ptr, wls_ptr, &a))
            return false;
         regs[dst] = a;
         break;

      case BI_OPCODE_IADD_IMM_I32:
         if (!eval_ir_src(P->src[0], regs, tls_ptr, wls_ptr, &a))
            return false;
         regs[dst] = a + P->index;
         break;

      case BI_OPCODE_IADD_U32: {
         if (!eval_ir_src(P->src[0], regs, tls_ptr, wls_ptr, &a) ||
             !eval_ir_src(P->src[1], regs, tls_ptr, wls_ptr, &b))
            return false;
         uint64_t sum = (uint64_t)a + (uint64_t)b;
         regs[dst] = (P->saturate && sum > UINT32_MAX) ? UINT32_MAX
                                                       : (uint32_t)sum;
         break;
      }

      case BI_OPCODE_ICMP_OR_U32: {
         bool cmp = false;
         if (!eval_ir_src(P->src[0], regs, tls_ptr, wls_ptr, &a) ||
             !eval_ir_src(P->src[1], regs, tls_ptr, wls_ptr, &b) ||
             !eval_ir_src(P->src[2], regs, tls_ptr, wls_ptr, &c) ||
             !eval_cmp_u32(P->cmpf, a, b, &cmp))
            return false;
         bool res = cmp || (c != 0);
         if (P->result_type == BI_RESULT_TYPE_I1)
            regs[dst] = res ? 1u : 0u;
         else if (P->result_type == BI_RESULT_TYPE_M1)
            regs[dst] = res ? ~0u : 0u;
         else
            return false;
         break;
      }

      default:
         return false;
      }
   }

   uint64_t base = ((uint64_t)regs[hi_reg] << 32) | (uint64_t)regs[lo_reg];
   *addr_out = base + (uint64_t)(int64_t)byte_offset;
   return true;
}

static bool
eval_ir_addr_seq(const bi_instr *const *seq, unsigned count,
                 unsigned lo_reg, unsigned hi_reg, int16_t byte_offset,
                 uint64_t tls_ptr, uint64_t *addr_out)
{
   return eval_ir_addr_seq_ex(seq, count, NULL, lo_reg, hi_reg, byte_offset,
                              tls_ptr, 0, addr_out);
}

static bool
eval_packed_va_src(uint8_t enc, unsigned fau_page, const uint32_t regs[64],
                   uint64_t tls_ptr, uint64_t wls_ptr, uint32_t *out)
{
   const unsigned type = enc >> 6;
   const unsigned val = enc & 0x3fu;

   if (type == 0 || type == 1) {
      *out = regs[val];
      return true;
   }
   if (type == 3) {
      if (val < 32) {
         *out = valhall_immediates[val];
         return true;
      }
      if (fau_page == 1) {
         const unsigned special = (val - 32u) >> 1;
         if (special == VA_FAU_SPECIAL_PAGE_1_THREAD_LOCAL_POINTER) {
            *out = (val & 1u) ? (uint32_t)(tls_ptr >> 32) : (uint32_t)tls_ptr;
            return true;
         }
         if (special == VA_FAU_SPECIAL_PAGE_1_WORKGROUP_LOCAL_POINTER) {
            *out = (val & 1u) ? (uint32_t)(wls_ptr >> 32) : (uint32_t)wls_ptr;
            return true;
         }
      }
   }
   return false;
}

static bool
eval_packed_addr_seq_ex(const uint64_t *words, unsigned count,
                        const uint32_t *init_regs, unsigned lo_reg,
                        unsigned hi_reg, int16_t encoded_off, uint64_t tls_ptr,
                        uint64_t wls_ptr, uint64_t *addr_out)
{
   uint32_t regs[64];
   if (init_regs)
      memcpy(regs, init_regs, sizeof(regs));
   else
      memset(regs, 0xA5, sizeof(regs));

   for (unsigned k = 0; k < count; ++k) {
      const uint64_t w = words[k];
      const unsigned opc = (unsigned)((w >> 48) & 0x1ffu);
      const unsigned fau_page = (unsigned)((w >> 57) & 0x3u);
      const unsigned dst = (unsigned)((w >> 40) & 0x3fu);
      const unsigned wrmask = (unsigned)((w >> 46) & 0x3u);

      if (opc == 0x000u)
         continue;

      if (wrmask != 0x3u)
         return false;

      uint32_t a = 0, b = 0, c = 0;

      if (opc == 0x091u) {
         /* MOV.i32 */
         if (!eval_packed_va_src((uint8_t)(w & 0xffu), fau_page, regs, tls_ptr,
                                 wls_ptr, &a))
            return false;
         regs[dst] = a;
      } else if (opc == 0x110u) {
         /* IADD_IMM.i32 */
         if (!eval_packed_va_src((uint8_t)(w & 0xffu), fau_page, regs, tls_ptr,
                                 wls_ptr, &a))
            return false;
         regs[dst] = a + (uint32_t)((w >> 8) & 0xffffffffu);
      } else if (opc == 0x0a0u && ((w >> 16) & 0xfu) == 0) {
         /* IADD.u32 */
         if (!eval_packed_va_src((uint8_t)(w & 0xffu), fau_page, regs, tls_ptr,
                                 wls_ptr, &a) ||
             !eval_packed_va_src((uint8_t)((w >> 8) & 0xffu), fau_page, regs,
                                 tls_ptr, wls_ptr, &b))
            return false;
         uint64_t sum = (uint64_t)a + (uint64_t)b;
         bool sat = ((w >> 30) & 1u) != 0;
         regs[dst] = (sat && sum > UINT32_MAX) ? UINT32_MAX : (uint32_t)sum;
      } else if (opc == 0x0f0u && ((w >> 24) & 0x3u) == 0) {
         /* ICMP_OR.u32 */
         const unsigned cond = (unsigned)((w >> 32) & 0x7u);
         const unsigned rtype = (unsigned)((w >> 30) & 0x3u);
         bool cmp = false;
         if (!eval_packed_va_src((uint8_t)(w & 0xffu), fau_page, regs, tls_ptr,
                                 wls_ptr, &a) ||
             !eval_packed_va_src((uint8_t)((w >> 8) & 0xffu), fau_page, regs,
                                 tls_ptr, wls_ptr, &b) ||
             !eval_packed_va_src((uint8_t)((w >> 16) & 0xffu), fau_page, regs,
                                 tls_ptr, wls_ptr, &c) ||
             !eval_cmp_u32(cond, a, b, &cmp))
            return false;
         bool res = cmp || (c != 0);
         if (rtype == VA_RESULT_TYPE_I1)
            regs[dst] = res ? 1u : 0u;
         else if (rtype == VA_RESULT_TYPE_M1)
            regs[dst] = res ? ~0u : 0u;
         else
            return false;
      } else {
         return false;
      }
   }

   uint64_t base = ((uint64_t)regs[hi_reg] << 32) | (uint64_t)regs[lo_reg];
   *addr_out = base + (uint64_t)(int64_t)encoded_off;
   return true;
}

static bool
eval_packed_addr_seq(const uint64_t *words, unsigned count,
                     unsigned lo_reg, unsigned hi_reg, int16_t encoded_off,
                     uint64_t tls_ptr, uint64_t *addr_out)
{
   return eval_packed_addr_seq_ex(words, count, NULL, lo_reg, hi_reg,
                                  encoded_off, tls_ptr, 0, addr_out);
}

/*
 * 核对一条已分配寄存器的 Valhall 线程栈访存指令：
 *   - 偏移 < 0x8000 时直接用 tls_ptr.0 / tls_ptr.1 与 byte_offset == offset；
 *   - 偏移 >= 0x8000 时用偶数对齐的 64 位寄存器对 (r2k, r2k+1) 与
 *     byte_offset == 0，且前面恰好有带进位的 3 指令序列：
 *       r2k   = IADD_IMM.i32 tls_ptr.0, #offset
 *       r2k+1 = ICMP_OR.u32.lt.i1 r2k, tls_ptr.0, 0x0
 *       r2k+1 = IADD.u32 tls_ptr.1, r2k+1
 *     并同时按 IR 与打包后的 64 位机器码在跨 4 GiB 边界的 tls_ptr 上求值校验。
 */
static bool
check_post_ra_tl_access(const bi_block *block, const bi_instr *I,
                        bool is_store, const uint64_t *code, unsigned instr_idx,
                        unsigned *effective_offset, const char *name)
{
   const unsigned addr_s = is_store ? 1 : 0;
   const bi_index lo = I->src[addr_s];
   const bi_index hi = I->src[addr_s + 1];
   const uint64_t packed_word = code[instr_idx];
   const int16_t encoded_off = (int16_t)((packed_word >> 8) & 0xffffu);

   CHECK(I->seg == BI_SEG_TL, "%s: expected BI_SEG_TL", name);
   CHECK(I->byte_offset >= 0 && I->byte_offset < 0x8000,
         "%s: byte_offset %d out of signed 16-bit non-negative range", name,
         I->byte_offset);
   CHECK(encoded_off == I->byte_offset,
         "%s: packed byte_offset %d != IR byte_offset %d", name,
         (int)encoded_off, I->byte_offset);

   if (lo.type == BI_INDEX_FAU) {
      CHECK(is_tls_ptr(lo, 0) && is_tls_ptr(hi, 1),
            "%s: direct TLS access does not use tls_ptr.0/1", name);
      *effective_offset = (unsigned)encoded_off;
      return true;
   }

   CHECK(lo.type == BI_INDEX_REGISTER && hi.type == BI_INDEX_REGISTER,
         "%s: indirect TLS address is not in registers", name);
   CHECK((lo.value & 1) == 0 && hi.value == lo.value + 1,
         "%s: indirect TLS address registers r%u:r%u not an aligned pair", name,
         lo.value, hi.value);
   CHECK(I->byte_offset == 0 && encoded_off == 0,
         "%s: indirect TLS access has non-zero byte_offset %d (packed %d)",
         name, I->byte_offset, (int)encoded_off);

   const bi_instr *p_lo = NULL, *p_carry = NULL, *p_hi = NULL;
   uint64_t w_lo = 0, w_carry = 0, w_hi = 0;
   unsigned carry_reg = 0;
   bool lo_clobbered = false, hi_clobbered = false;
   unsigned cur_idx = instr_idx;

   /* 收集地址计算序列，同时也支持在旧序列（IADD_IMM + MOV）上收集以供求值对比 */
   const bi_instr *eval_ir_rev[4];
   uint64_t eval_word_rev[4];
   unsigned eval_n = 0;

   for (const struct list_head *cur = I->link.prev; cur != &block->instructions;
        cur = cur->prev) {
      const bi_instr *P = list_entry(cur, bi_instr, link);
      if (cur_idx == 0)
         break;
      cur_idx--;
      const uint64_t pw = code[cur_idx];

      if (!p_hi && instr_writes_reg(P, hi.value)) {
         if (eval_n < ARRAY_SIZE(eval_ir_rev)) {
            eval_ir_rev[eval_n] = P;
            eval_word_rev[eval_n] = pw;
            eval_n++;
         }
         if (P->op == BI_OPCODE_IADD_U32 && !P->saturate &&
             is_reg_eq(P->dest[0], hi.value) &&
             ((is_tls_ptr(P->src[0], 1) && P->src[1].type == BI_INDEX_REGISTER) ||
              (is_tls_ptr(P->src[1], 1) && P->src[0].type == BI_INDEX_REGISTER))) {
            p_hi = P;
            w_hi = pw;
            carry_reg = is_tls_ptr(P->src[0], 1) ? P->src[1].value : P->src[0].value;
         } else {
            hi_clobbered = true;
         }
         continue;
      }

      if (p_hi && !p_carry && instr_writes_reg(P, carry_reg)) {
         if (eval_n < ARRAY_SIZE(eval_ir_rev)) {
            eval_ir_rev[eval_n] = P;
            eval_word_rev[eval_n] = pw;
            eval_n++;
         }
         const bool cmp_lt = P->cmpf == BI_CMPF_LT &&
                             is_reg_eq(P->src[0], lo.value) &&
                             is_tls_ptr(P->src[1], 0);
         const bool cmp_gt = P->cmpf == BI_CMPF_GT &&
                             is_tls_ptr(P->src[0], 0) &&
                             is_reg_eq(P->src[1], lo.value);
         if (P->op == BI_OPCODE_ICMP_OR_U32 && is_reg_eq(P->dest[0], carry_reg) &&
             P->result_type == BI_RESULT_TYPE_I1 && is_va_zero_fau(P->src[2]) &&
             (cmp_lt || cmp_gt)) {
            p_carry = P;
            w_carry = pw;
         } else {
            hi_clobbered = true;
         }
         continue;
      }

      if (!p_lo && instr_writes_reg(P, lo.value)) {
         if (eval_n < ARRAY_SIZE(eval_ir_rev)) {
            eval_ir_rev[eval_n] = P;
            eval_word_rev[eval_n] = pw;
            eval_n++;
         }
         if (P->op == BI_OPCODE_IADD_IMM_I32 && is_reg_eq(P->dest[0], lo.value) &&
             is_tls_ptr(P->src[0], 0)) {
            p_lo = P;
            w_lo = pw;
         } else {
            lo_clobbered = true;
         }
         if (p_lo && ((p_hi && p_carry) || hi_clobbered))
            break;
         continue;
      }

      /* 防止在找到 p_hi / p_carry 之前 lo 被别的指令改写 */
      if (p_lo && (!p_hi || !p_carry) && instr_writes_reg(P, lo.value)) {
         lo_clobbered = true;
         break;
      }
   }

   CHECK(!lo_clobbered && !hi_clobbered && p_lo && p_carry && p_hi,
         "%s: indirect TLS r%u:r%u missing 64-bit carry sequence "
         "(p_lo=%d p_carry=%d p_hi=%d lo_clob=%d hi_clob=%d)",
         name, lo.value, hi.value, p_lo != NULL, p_carry != NULL, p_hi != NULL,
         lo_clobbered, hi_clobbered);

   const unsigned add_imm = p_lo ? p_lo->index : 0;
   *effective_offset = add_imm + (unsigned)encoded_off;

   if (p_lo && p_carry && p_hi) {
      /* 核对三条打包机器码的关键位域 */
      CHECK(((w_lo >> 48) & 0x1ffu) == 0x110u && ((w_lo >> 57) & 0x3u) == 1u &&
               (uint32_t)((w_lo >> 8) & 0xffffffffu) == add_imm,
            "%s: packed IADD_IMM word 0x%" PRIx64 " mismatch", name, w_lo);
      CHECK(((w_carry >> 48) & 0x1ffu) == 0x0f0u &&
               ((w_carry >> 24) & 0x3u) == 0u &&
               ((w_carry >> 57) & 0x3u) == 1u &&
               ((w_carry >> 30) & 0x3u) == VA_RESULT_TYPE_I1 &&
               (((w_carry >> 32) & 0x7u) == VA_CONDITION_LT ||
                ((w_carry >> 32) & 0x7u) == VA_CONDITION_GT),
            "%s: packed ICMP_OR word 0x%" PRIx64 " mismatch", name, w_carry);
      CHECK(((w_hi >> 48) & 0x1ffu) == 0x0a0u && ((w_hi >> 16) & 0xfu) == 0u &&
               ((w_hi >> 57) & 0x3u) == 1u && ((w_hi >> 30) & 1u) == 0u,
            "%s: packed IADD.u32 word 0x%" PRIx64 " mismatch", name, w_hi);
   }

   /* 反转为正序，在跨 4 GiB 边界与不跨边界两个基址上同时核对 IR 与机器码语义 */
   if (eval_n > 0 && p_lo) {
      const bi_instr *eval_ir[4];
      uint64_t eval_word[4];
      for (unsigned k = 0; k < eval_n; ++k) {
         eval_ir[k] = eval_ir_rev[eval_n - 1 - k];
         eval_word[k] = eval_word_rev[eval_n - 1 - k];
      }

      const uint64_t test_bases[] = {
         0x00000001FFFFF000ull, /* 低字距 4 GiB 仅 0x1000，>= 0x8000 必然进位 */
         0x0000000100001000ull, /* 不进位基址 */
      };
      for (unsigned t = 0; t < ARRAY_SIZE(test_bases); ++t) {
         const uint64_t base = test_bases[t];
         const uint64_t want = base + (uint64_t)(*effective_offset);
         uint64_t got_ir = 0, got_bin = 0;

         CHECK(eval_ir_addr_seq(eval_ir, eval_n, lo.value, hi.value,
                                (int16_t)I->byte_offset, base, &got_ir),
               "%s: IR address eval failed", name);
         CHECK(got_ir == want,
               "%s: IR address eval base=0x%" PRIx64 " + 0x%x -> 0x%" PRIx64
               ", want 0x%" PRIx64,
               name, base, *effective_offset, got_ir, want);

         CHECK(eval_packed_addr_seq(eval_word, eval_n, lo.value, hi.value,
                                    encoded_off, base, &got_bin),
               "%s: packed Valhall address eval failed", name);
         CHECK(got_bin == want,
               "%s: packed Valhall address eval base=0x%" PRIx64
               " + 0x%x -> 0x%" PRIx64 ", want 0x%" PRIx64,
               name, base, *effective_offset, got_bin, want);
      }
   }

   return !lo_clobbered && !hi_clobbered && p_lo && p_carry && p_hi;
}

/* 核对 bi_store_tl / bi_load_tl 刚发出时的初始 SSA 带进位 3 指令序列 */
static void
check_initial_ssa_carry_seq(const bi_block *block, const bi_instr *mem,
                            bool is_store, unsigned offset, const char *name)
{
   const unsigned addr_s = is_store ? 1 : 0;
   const bi_index addr_lo = mem->src[addr_s];
   const bi_index addr_hi = mem->src[addr_s + 1];

   bi_instr *i_hi = mem->link.prev != &block->instructions
                       ? bi_prev_op((bi_instr *)mem)
                       : NULL;
   bi_instr *i_carry =
      (i_hi && i_hi->link.prev != &block->instructions) ? bi_prev_op(i_hi) : NULL;
   bi_instr *i_lo = (i_carry && i_carry->link.prev != &block->instructions)
                       ? bi_prev_op(i_carry)
                       : NULL;

   CHECK(mem->byte_offset == 0 && i_lo != NULL && i_carry != NULL && i_hi != NULL,
         "%s: %s at 0x%x missing initial 3-instr carry sequence", name,
         is_store ? "store" : "load", offset);
   if (!i_lo || !i_carry || !i_hi)
      return;

   CHECK(i_lo->op == BI_OPCODE_IADD_IMM_I32 && i_lo->no_spill &&
            is_tls_ptr(i_lo->src[0], 0) && i_lo->index == offset &&
            bi_is_equiv(addr_lo, i_lo->dest[0]),
         "%s: %s initial IADD_IMM(tls_ptr.0, 0x%x) mismatch", name,
         is_store ? "store" : "load", offset);
   CHECK(i_carry->op == BI_OPCODE_ICMP_OR_U32 && i_carry->no_spill &&
            i_carry->cmpf == BI_CMPF_LT &&
            i_carry->result_type == BI_RESULT_TYPE_I1 &&
            bi_is_equiv(i_carry->src[0], i_lo->dest[0]) &&
            is_tls_ptr(i_carry->src[1], 0) && is_va_zero_fau(i_carry->src[2]),
         "%s: %s initial ICMP_OR.u32.lt.i1 carry mismatch", name,
         is_store ? "store" : "load");
   CHECK(i_hi->op == BI_OPCODE_IADD_U32 && i_hi->no_spill && !i_hi->saturate &&
            is_tls_ptr(i_hi->src[0], 1) &&
            bi_is_equiv(i_hi->src[1], i_carry->dest[0]) &&
            bi_is_equiv(addr_hi, i_hi->dest[0]),
         "%s: %s initial IADD.u32(tls_ptr.1, carry) mismatch", name,
         is_store ? "store" : "load");
}

/*
 * 用例 1：直接构造偏移 0x7ff0、0x8000、0x9800、0x10000 的溢出存取（32/64/128 位），
 * 核对 IR 形态、寄存器配对、带进位指令序列与打包出的机器码。
 */
static void
test_direct_valhall_offset(void *memctx, unsigned offset, unsigned bits)
{
   char name[96];
   snprintf(name, sizeof(name), "direct_valhall_0x%x_%ub", offset, bits);

   bi_builder *b = valhall_builder(memctx, offset + bits / 8);
   bi_context *ctx = b->shader;
   const unsigned words = bits / 32;

   bi_index val;
   if (words == 1) {
      val = bi_iadd_imm_i32(b, va_zero_fau(), 0x1234);
   } else {
      bi_index elems[4];
      for (unsigned w = 0; w < words; ++w)
         elems[w] = bi_iadd_imm_i32(b, va_zero_fau(), 0x100 + w);
      val = bi_temp(ctx);
      bi_instr *col = bi_collect_i32_to(b, val, words);
      for (unsigned w = 0; w < words; ++w)
         col->src[w] = elems[w];
   }

   bi_instr *st = bi_store_tl(b, bits, val, offset, BI_TL_SPILL_SSA);
   ctx->spills++;
   bi_index loaded = bi_temp(ctx);
   bi_instr *ld = bi_load_tl(b, bits, loaded, offset, BI_TL_SPILL_SSA);
   ctx->fills++;

   /* 核对 bi_store_tl / bi_load_tl 生成的初始 IR */
   if (offset < 0x8000) {
      CHECK(st->byte_offset == (int32_t)offset && is_tls_ptr(st->src[1], 0) &&
               is_tls_ptr(st->src[2], 1),
            "%s: store below 0x8000 did not use direct tls_ptr + byte_offset",
            name);
      CHECK(ld->byte_offset == (int32_t)offset && is_tls_ptr(ld->src[0], 0) &&
               is_tls_ptr(ld->src[1], 1),
            "%s: load below 0x8000 did not use direct tls_ptr + byte_offset",
            name);
   } else {
      const bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
      check_initial_ssa_carry_seq(entry, st, true, offset, name);
      check_initial_ssa_carry_seq(entry, ld, false, offset, name);
   }

   /* 消费 loaded，避免被 DCE 删掉 */
   bi_store(b, bits, loaded, bi_fau(BIR_FAU_WLS_PTR, false),
            bi_fau(BIR_FAU_WLS_PTR, true), BI_SEG_WLS, 0);

   struct bi_alloc_config cfg = {0};
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   const unsigned n_words = allocate_and_pack_valhall(ctx, &cfg, &binary, name);
   const uint64_t *code = (const uint64_t *)binary.data;

   unsigned idx = 0, stores_seen = 0, loads_seen = 0;
   unsigned add_imms_seen = 0, carries_seen = 0, hi_adds_seen = 0;
   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block(block, I) {
         CHECK(idx < n_words, "%s: more IR instructions than packed words",
               name);
         if (idx >= n_words)
            break;

         const unsigned this_idx = idx++;
         const uint64_t word = code[this_idx];

         if (I->op == BI_OPCODE_IADD_IMM_I32 && is_tls_ptr(I->src[0], 0)) {
            const uint32_t packed_imm = (uint32_t)((word >> 8) & 0xffffffffu);
            CHECK(packed_imm == offset,
                  "%s: packed IADD_IMM immediate 0x%x != 0x%x", name,
                  packed_imm, offset);
            add_imms_seen++;
         } else if (I->op == BI_OPCODE_ICMP_OR_U32 &&
                    is_tls_ptr(I->src[1], 0)) {
            carries_seen++;
         } else if (I->op == BI_OPCODE_IADD_U32 && is_tls_ptr(I->src[0], 1)) {
            hi_adds_seen++;
         }

         if (I->seg == BI_SEG_TL &&
             (is_tl_store_op(I->op) || is_tl_load_op(I->op))) {
            const bool is_store = is_tl_store_op(I->op);
            unsigned eff = 0;

            check_post_ra_tl_access(block, I, is_store, code, this_idx, &eff,
                                    name);
            CHECK(eff == offset, "%s: %s landed at 0x%x, expected 0x%x", name,
                  is_store ? "store" : "load", eff, offset);

            if (is_store)
               stores_seen++;
            else
               loads_seen++;
         }
      }
   }

   CHECK(stores_seen == 1 && loads_seen == 1,
         "%s: expected 1 TL store and 1 TL load, got %u/%u", name, stores_seen,
         loads_seen);
   if (offset < 0x8000) {
      CHECK(add_imms_seen == 0 && carries_seen == 0 && hi_adds_seen == 0,
            "%s: fast path (< 0x8000) unexpectedly emitted %u/%u/%u addr ops",
            name, add_imms_seen, carries_seen, hi_adds_seen);
   } else {
      CHECK(add_imms_seen == 2 && carries_seen == 2 && hi_adds_seen == 2,
            "%s: expected 2/2/2 carry addr ops, got %u/%u/%u", name,
            add_imms_seen, carries_seen, hi_adds_seen);
   }

   util_dynarray_fini(&binary);
}

/*
 * 构造一个带循环、高寄存器压力的 Valhall 着色器（起点 tls_size = base_tls），
 * 压低 ssa_spill_regs 使 SSA 预溢出把循环累加器 phi 与常规值一起溢出到
 * >= base_tls 的线程栈偏移上；分别核 bi_spill_check 与打包结果。
 */
static void
test_ssa_spill_and_mem_phi_at_offset(void *memctx, unsigned base_tls)
{
   char name[96];
   snprintf(name, sizeof(name), "ssa_spill_mem_phi_0x%x", base_tls);

   bi_builder *b = valhall_builder(memctx, base_tls);
   bi_context *ctx = b->shader;
   bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   bi_block *header = bit_block(ctx);
   bi_block *body = bit_block(ctx);
   bi_block *exit = bit_block(ctx);

   header->loop_header = true;
   bi_block_add_successor(entry, header);
   bi_block_add_successor(header, body);
   bi_block_add_successor(header, exit);
   bi_block_add_successor(body, header);

   bi_index c = bi_iadd_imm_i32(b, va_zero_fau(), 1);
   bi_index t = bi_iadd_u32(b, c, c, false);

   /* 10 个在循环里活着的值 + 2 个循环携带 phi，配合 ssa_spill_regs = 6 触发
    * 常规值与 phi 的 SSA 预溢出 */
   bi_index live_vals[10];
   live_vals[0] = bi_iadd_u32(b, t, t, false);
   for (unsigned i = 1; i < ARRAY_SIZE(live_vals); ++i)
      live_vals[i] = bi_iadd_u32(b, live_vals[i - 1], t, false);

   bi_index init_i = bi_iadd_u32(b, live_vals[9], t, false);
   bi_index init_acc = bi_iadd_u32(b, init_i, t, false);

   bi_builder hb = bi_init_builder(ctx, bi_after_block(header));
   bi_index idx = bi_temp(ctx), acc = bi_temp(ctx);
   bi_instr *phi_i = bi_phi_to(&hb, idx, 2);
   bi_instr *phi_acc = bi_phi_to(&hb, acc, 2);
   bi_branchz_i16(&hb, idx, va_zero_fau(), BI_CMPF_NE)->branch_target = exit;

   bi_builder bb = bi_init_builder(ctx, bi_after_block(body));
   bi_index s = idx;
   for (unsigned i = 0; i < ARRAY_SIZE(live_vals); ++i)
      s = bi_iadd_u32(&bb, s, live_vals[i], false);
   bi_index next_acc = bi_iadd_u32(&bb, acc, s, false);
   bi_index next_i = bi_iadd_u32(&bb, idx, s, false);
   bi_branchz_i16(&bb, va_zero_fau(), va_zero_fau(), BI_CMPF_EQ)->branch_target =
      header;

   const unsigned e_src = bi_predecessor_index(header, entry);
   const unsigned b_src = bi_predecessor_index(header, body);
   phi_i->src[e_src] = init_i;
   phi_i->src[b_src] = next_i;
   phi_acc->src[e_src] = init_acc;
   phi_acc->src[b_src] = next_acc;

   bi_builder xb = bi_init_builder(ctx, bi_after_block(exit));
   bi_index out = bi_iadd_u32(&xb, acc, idx, false);
   for (unsigned i = 0; i < ARRAY_SIZE(live_vals); ++i)
      out = bi_iadd_u32(&xb, out, live_vals[i], false);
   bi_store_i32(&xb, out, bi_fau(BIR_FAU_WLS_PTR, false),
                bi_fau(BIR_FAU_WLS_PTR, true), BI_SEG_WLS, 0);

   /* 第一段：单独运行 bi_spill_ssa + bi_repair_ssa + bi_out_of_ssa 并用
    * bi_spill_check 核对（验证 bi_spill_check.c 在高偏移下正确还原槽号） */
   init_dom_frontiers(ctx);
   struct bi_spill_check *snap = bi_spill_check_begin(ctx);
   bi_compute_liveness_ssa(ctx);
   unsigned new_tls = bi_spill_ssa(ctx, 6, base_tls);
   CHECK(new_tls > base_tls, "%s: expected SSA spilling above 0x%x, got 0x%x",
         name, base_tls, new_tls);
   bi_repair_ssa(ctx);
   va_lower_split_64bit(ctx);
   CHECK(bi_spill_check_run(ctx, snap, "SSA spilling"),
         "%s: bi_spill_check failed after SSA spilling", name);
   bi_out_of_ssa(ctx);
   CHECK(bi_spill_check_run(ctx, snap, "out of SSA"),
         "%s: bi_spill_check failed after out of SSA", name);
   ralloc_free(snap);

   /* 第二段：同结构走完整 bi_register_allocate + bi_pack_valhall */
   bi_builder *b2 = valhall_builder(memctx, base_tls);
   bi_context *ctx2 = b2->shader;
   bi_block *e2 = list_first_entry(&ctx2->blocks, bi_block, link);
   bi_block *h2 = bit_block(ctx2);
   bi_block *bd2 = bit_block(ctx2);
   bi_block *x2 = bit_block(ctx2);

   h2->loop_header = true;
   bi_block_add_successor(e2, h2);
   bi_block_add_successor(h2, bd2);
   bi_block_add_successor(h2, x2);
   bi_block_add_successor(bd2, h2);

   bi_index c2 = bi_iadd_imm_i32(b2, va_zero_fau(), 1);
   bi_index t2 = bi_iadd_u32(b2, c2, c2, false);
   bi_index lv2[10];
   lv2[0] = bi_iadd_u32(b2, t2, t2, false);
   for (unsigned i = 1; i < ARRAY_SIZE(lv2); ++i)
      lv2[i] = bi_iadd_u32(b2, lv2[i - 1], t2, false);
   bi_index ii2 = bi_iadd_u32(b2, lv2[9], t2, false);
   bi_index ia2 = bi_iadd_u32(b2, ii2, t2, false);

   bi_builder hb2 = bi_init_builder(ctx2, bi_after_block(h2));
   bi_index idx2 = bi_temp(ctx2), acc2 = bi_temp(ctx2);
   bi_instr *pi2 = bi_phi_to(&hb2, idx2, 2);
   bi_instr *pa2 = bi_phi_to(&hb2, acc2, 2);
   bi_branchz_i16(&hb2, idx2, va_zero_fau(), BI_CMPF_NE)->branch_target = x2;

   bi_builder bb2 = bi_init_builder(ctx2, bi_after_block(bd2));
   bi_index s2 = idx2;
   for (unsigned i = 0; i < ARRAY_SIZE(lv2); ++i)
      s2 = bi_iadd_u32(&bb2, s2, lv2[i], false);
   bi_index na2 = bi_iadd_u32(&bb2, acc2, s2, false);
   bi_index ni2 = bi_iadd_u32(&bb2, idx2, s2, false);
   bi_branchz_i16(&bb2, va_zero_fau(), va_zero_fau(), BI_CMPF_EQ)
      ->branch_target = h2;

   pi2->src[bi_predecessor_index(h2, e2)] = ii2;
   pi2->src[bi_predecessor_index(h2, bd2)] = ni2;
   pa2->src[bi_predecessor_index(h2, e2)] = ia2;
   pa2->src[bi_predecessor_index(h2, bd2)] = na2;

   bi_builder xb2 = bi_init_builder(ctx2, bi_after_block(x2));
   bi_index out2 = bi_iadd_u32(&xb2, acc2, idx2, false);
   for (unsigned i = 0; i < ARRAY_SIZE(lv2); ++i)
      out2 = bi_iadd_u32(&xb2, out2, lv2[i], false);
   bi_store_i32(&xb2, out2, bi_fau(BIR_FAU_WLS_PTR, false),
                bi_fau(BIR_FAU_WLS_PTR, true), BI_SEG_WLS, 0);

   struct bi_alloc_config cfg = {.ssa_spill_regs = 6};
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   const unsigned n_words = allocate_and_pack_valhall(ctx2, &cfg, &binary, name);
   const uint64_t *code = (const uint64_t *)binary.data;

   CHECK(ctx2->info.tls_size > base_tls,
         "%s: final tls_size 0x%x did not grow beyond 0x%x", name,
         ctx2->info.tls_size, base_tls);

   unsigned w_idx = 0, tl_count = 0;
   bi_foreach_block(ctx2, block) {
      bi_foreach_instr_in_block(block, I) {
         if (w_idx >= n_words)
            break;
         const unsigned this_idx = w_idx++;

         if (I->seg == BI_SEG_TL &&
             (is_tl_store_op(I->op) || is_tl_load_op(I->op))) {
            unsigned eff = 0;
            check_post_ra_tl_access(block, I, is_tl_store_op(I->op), code,
                                    this_idx, &eff, name);
            CHECK(eff >= base_tls && eff < ctx2->info.tls_size,
                  "%s: spill access offset 0x%x outside [0x%x, 0x%x)", name,
                  eff, base_tls, ctx2->info.tls_size);
            tl_count++;
         }
      }
   }
   CHECK(tl_count > 0, "%s: expected at least one TLS spill access", name);

   util_dynarray_fini(&binary);
}

/*
 * 用例 3：在 tls_size = 0x7ff0 / 0x8000 / 0x10000 下触发 LCRA 逐次溢出，
 * 并在 BIFROST_DBG_SPILLCHECK 下同时核对 bi_spill_check 与增量 LCRA 分配。
 */
static void
test_lcra_spill_at_offset(void *memctx, unsigned base_tls)
{
   char name[96];
   snprintf(name, sizeof(name), "lcra_spill_0x%x", base_tls);

   bi_builder *b = valhall_builder(memctx, base_tls);
   bi_context *ctx = b->shader;

   /* 20 个 3 字宽的值：SSA 需求 <= 64（不触发 SSA 预溢出），但 Valhall 每个
    * 3 字宽值必须偶数对齐占 4 槽，必然走进 LCRA 逐次溢出。 */
   bi_index c = bi_iadd_imm_i32(b, va_zero_fau(), 1);
   bi_index t = bi_iadd_u32(b, c, c, false);

   enum { N_VEC3 = 20 };
   bi_index vecs[N_VEC3];
   for (unsigned i = 0; i < N_VEC3; ++i) {
      bi_index x = bi_iadd_u32(b, t, t, false);
      vecs[i] = bi_temp(ctx);
      bi_instr *col = bi_collect_i32_to(b, vecs[i], 3);
      col->src[0] = x;
      col->src[1] = x;
      col->src[2] = x;
   }

   for (unsigned i = 0; i < N_VEC3; ++i) {
      bi_store_i96(b, vecs[i], bi_fau(BIR_FAU_WLS_PTR, false),
                   bi_fau(BIR_FAU_WLS_PTR, true), BI_SEG_WLS, (int32_t)(i * 16));
   }

   const unsigned saved_dbg = bifrost_debug;
   bifrost_debug |= BIFROST_DBG_SPILLCHECK;

   struct bi_alloc_config cfg = {0};
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   const unsigned n_words = allocate_and_pack_valhall(ctx, &cfg, &binary, name);
   const uint64_t *code = (const uint64_t *)binary.data;

   bifrost_debug = saved_dbg;

   CHECK(ctx->spill_stats.lcra_rounds > 0,
         "%s: expected LCRA spilling (lcra_rounds=%u, ssa_spills=%u)", name,
         ctx->spill_stats.lcra_rounds, ctx->spill_stats.ssa_spills);
   CHECK(ctx->info.tls_size > base_tls,
         "%s: tls_size 0x%x did not grow beyond 0x%x", name, ctx->info.tls_size,
         base_tls);

   unsigned w_idx = 0, lcra_tl = 0;
   bi_foreach_block(ctx, block) {
      bi_foreach_instr_in_block(block, I) {
         if (w_idx >= n_words)
            break;
         const unsigned this_idx = w_idx++;

         if (I->seg == BI_SEG_TL &&
             (is_tl_store_op(I->op) || is_tl_load_op(I->op))) {
            unsigned eff = 0;
            check_post_ra_tl_access(block, I, is_tl_store_op(I->op), code,
                                    this_idx, &eff, name);
            CHECK(eff >= base_tls && eff < ctx->info.tls_size,
                  "%s: LCRA spill offset 0x%x outside [0x%x, 0x%x)", name, eff,
                  base_tls, ctx->info.tls_size);
            if (I->tl_origin == BI_TL_SPILL_LCRA)
               lcra_tl++;
         }
      }
   }
   CHECK(lcra_tl > 0, "%s: expected LCRA spill TL accesses, got 0", name);

   util_dynarray_fini(&binary);
}

/*
 * 用例 4：4 GiB 边界进位语义求值。
 * 显式以低字 0xFFFFF000、偏移 0x9800（期望高字 +1、低字 0x00008800）以及
 * 刚好进位/刚好不进位边界，对实际编译并打包后的 IR 与 64 位 Valhall 机器码求值。
 */
static void
test_4gib_carry_eval(void *memctx)
{
   static const struct {
      const char *label;
      uint32_t base_hi;
      uint32_t base_lo;
      unsigned offset;
      uint32_t want_hi;
      uint32_t want_lo;
   } cases[] = {
      {"cross_4gib_9800", 0x00000001u, 0xFFFFF000u, 0x9800u, 0x00000002u,
       0x00008800u},
      {"exact_rollover_8000", 0x00000000u, 0xFFFF8000u, 0x8000u, 0x00000001u,
       0x00000000u},
      {"below_boundary_8000", 0x00000005u, 0xFFFF7FFFu, 0x8000u, 0x00000005u,
       0xFFFFFFFFu},
      {"cross_4gib_10000", 0x00000003u, 0xFFFFF000u, 0x10000u, 0x00000004u,
       0x0000F000u},
      {"no_carry_9800", 0x00000003u, 0x00001000u, 0x9800u, 0x00000003u,
       0x0000A800u},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); ++c) {
      bi_builder *b = valhall_builder(memctx, cases[c].offset + 4);
      bi_context *ctx = b->shader;

      bi_index val = bi_iadd_imm_i32(b, va_zero_fau(), 0x55AA);
      bi_store_tl(b, 32, val, cases[c].offset, BI_TL_SPILL_SSA);
      ctx->spills++;
      bi_index loaded = bi_temp(ctx);
      bi_load_tl(b, 32, loaded, cases[c].offset, BI_TL_SPILL_SSA);
      ctx->fills++;
      bi_store(b, 32, loaded, bi_fau(BIR_FAU_WLS_PTR, false),
               bi_fau(BIR_FAU_WLS_PTR, true), BI_SEG_WLS, 0);

      struct bi_alloc_config cfg = {0};
      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      const unsigned n_words =
         allocate_and_pack_valhall(ctx, &cfg, &binary, cases[c].label);
      const uint64_t *code = (const uint64_t *)binary.data;

      const uint64_t base =
         ((uint64_t)cases[c].base_hi << 32) | (uint64_t)cases[c].base_lo;
      const uint64_t want =
         ((uint64_t)cases[c].want_hi << 32) | (uint64_t)cases[c].want_lo;

      unsigned w_idx = 0, checked = 0;
      bi_foreach_block(ctx, block) {
         bi_foreach_instr_in_block(block, I) {
            if (w_idx >= n_words)
               break;
            const unsigned this_idx = w_idx++;

            if (I->seg != BI_SEG_TL ||
                (!is_tl_store_op(I->op) && !is_tl_load_op(I->op)))
               continue;

            const bool is_store = is_tl_store_op(I->op);
            const unsigned addr_s = is_store ? 1 : 0;
            const bi_index lo = I->src[addr_s];
            const bi_index hi = I->src[addr_s + 1];
            const int16_t encoded_off =
               (int16_t)((code[this_idx] >> 8) & 0xffffu);

            const bi_instr *seq_rev[4];
            uint64_t word_rev[4];
            unsigned n = 0;
            unsigned cur_idx = this_idx;

            for (const struct list_head *cur = I->link.prev;
                 cur != &block->instructions && cur_idx > 0; cur = cur->prev) {
               const bi_instr *P = list_entry(cur, bi_instr, link);
               cur_idx--;
               if (instr_writes_reg(P, lo.value) ||
                   instr_writes_reg(P, hi.value)) {
                  if (n < ARRAY_SIZE(seq_rev)) {
                     seq_rev[n] = P;
                     word_rev[n] = code[cur_idx];
                     n++;
                  }
                  if (P->op == BI_OPCODE_IADD_IMM_I32 &&
                      is_reg_eq(P->dest[0], lo.value))
                     break;
               }
            }

            const bi_instr *seq[4];
            uint64_t words[4];
            for (unsigned k = 0; k < n; ++k) {
               seq[k] = seq_rev[n - 1 - k];
               words[k] = word_rev[n - 1 - k];
            }

            uint64_t got_ir = 0, got_bin = 0;
            CHECK(n > 0 && eval_ir_addr_seq(seq, n, lo.value, hi.value,
                                            (int16_t)I->byte_offset, base,
                                            &got_ir),
                  "%s: IR eval failed", cases[c].label);
            CHECK(got_ir == want,
                  "%s: IR addr 0x%08x_%08x != want 0x%08x_%08x",
                  cases[c].label, (uint32_t)(got_ir >> 32), (uint32_t)got_ir,
                  cases[c].want_hi, cases[c].want_lo);

            CHECK(n > 0 && eval_packed_addr_seq(words, n, lo.value, hi.value,
                                                encoded_off, base, &got_bin),
                  "%s: packed binary eval failed", cases[c].label);
            CHECK(got_bin == want,
                  "%s: packed addr 0x%08x_%08x != want 0x%08x_%08x",
                  cases[c].label, (uint32_t)(got_bin >> 32), (uint32_t)got_bin,
                  cases[c].want_hi, cases[c].want_lo);
            checked++;
         }
      }
      CHECK(checked == 2, "%s: expected 2 TL accesses, got %u", cases[c].label,
            checked);

      util_dynarray_fini(&binary);
   }
}

/*
 * 用例 5：bi_handle_segment（Valhall TLS / WLS 段地址计算）。
 * 分别覆盖：
 *   - 非常量偏移（r0 预装入动态偏移，经 load/store 与 WLS atomic offset==NULL），
 *     在 TLS 与 WLS 两段上同时对 post-RA IR 与打包后的 64 位机器码双路求值，
 *     核对 0xFFFFF000 + 0x9800 进位、刚好 4 GiB 回绕、不进位与 0 偏移边界；
 *   - 大常量偏移（0x8000、0x9800、0x10000）走 IADD_IMM 带进位序列并双路求值；
 *   - int16 范围内常量偏移（0、0x100、0x7ff0）走硬件 64 位加立即数快路径，
 *     零额外指令。
 */
static void
test_handle_segment_dynamic(void *memctx, enum bi_seg seg, bool pass_offset_ptr)
{
   const bool wls = (seg == BI_SEG_WLS);
   const enum bir_fau fau = wls ? BIR_FAU_WLS_PTR : BIR_FAU_TLS_PTR;
   const char *seg_name = wls ? "wls" : "tls";
   char name[96];
   snprintf(name, sizeof(name), "handle_segment_dyn_%s_%s", seg_name,
            pass_offset_ptr ? "mem" : "nooff");

   bi_builder *b = valhall_builder(memctx, 0x20000);
   bi_context *ctx = b->shader;

   /* r0 预装入作为非常量 32 位段内偏移，r1 预装入作为待存数据，防止被常量折叠 */
   bi_index off_ssa = bi_mov_i32(b, bi_register(0));
   bi_index val_ssa = bi_mov_i32(b, bi_register(1));

   bi_index addr_lo = off_ssa;
   bi_index addr_hi = bi_zero();
   int16_t imm_off = 0;

   bi_handle_segment(b, &addr_lo, &addr_hi, seg,
                     pass_offset_ptr ? &imm_off : NULL);

   CHECK(imm_off == 0, "%s: dynamic offset unexpectedly set imm_off=%d", name,
         (int)imm_off);

   bi_store_i32(b, val_ssa, addr_lo, addr_hi, seg, imm_off);

   va_optimize(ctx);

   struct bi_alloc_config cfg = {0};
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   const unsigned n_words = allocate_and_pack_valhall(ctx, &cfg, &binary, name);
   const uint64_t *code = (const uint64_t *)binary.data;

   const bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   const bi_instr *prefix_ir[16];
   uint64_t prefix_words[16];
   unsigned prefix_n = 0;
   const bi_instr *store = NULL;
   uint64_t store_word = 0;
   unsigned w_idx = 0;

   bi_foreach_instr_in_block(entry, I) {
      CHECK(w_idx < n_words, "%s: IR exceeds packed words", name);
      if (w_idx >= n_words)
         break;
      const uint64_t pw = code[w_idx++];
      if (I->op == BI_OPCODE_STORE_I32 && I->seg == seg) {
         store = I;
         store_word = pw;
         break;
      }
      CHECK(prefix_n < ARRAY_SIZE(prefix_ir), "%s: unexpected long prefix",
            name);
      if (prefix_n < ARRAY_SIZE(prefix_ir)) {
         prefix_ir[prefix_n] = I;
         prefix_words[prefix_n] = pw;
         prefix_n++;
      }
   }

   CHECK(store != NULL, "%s: missing STORE.i32", name);
   if (!store) {
      util_dynarray_fini(&binary);
      return;
   }

   const bi_index lo = store->src[1];
   const bi_index hi = store->src[2];
   const int16_t encoded_off = (int16_t)((store_word >> 8) & 0xffffu);

   CHECK(lo.type == BI_INDEX_REGISTER && hi.type == BI_INDEX_REGISTER &&
            (lo.value & 1) == 0 && hi.value == lo.value + 1,
         "%s: dynamic seg addr not aligned register pair", name);
   CHECK(store->byte_offset == 0 && encoded_off == 0,
         "%s: dynamic seg store has non-zero offset %d (packed %d)", name,
         store->byte_offset, (int)encoded_off);

   /* 核对 post-RA 序列含 ICMP_OR.u32.lt.i1 与 IADD.u32 高字进位，且与 COLLECT
    * 原地融合进目标对（无多余 MOV） */
   bool saw_lo_add = false, saw_carry = false, saw_hi_add = false;
   unsigned movs_after_lo = 0;
   for (unsigned k = 0; k < prefix_n; ++k) {
      const bi_instr *P = prefix_ir[k];
      if (P->op == BI_OPCODE_IADD_U32 && !P->saturate &&
          is_seg_ptr(P->src[0], fau, 0))
         saw_lo_add = true;
      else if (P->op == BI_OPCODE_ICMP_OR_U32 && P->cmpf == BI_CMPF_LT &&
               P->result_type == BI_RESULT_TYPE_I1 &&
               is_seg_ptr(P->src[1], fau, 0) && is_va_zero_fau(P->src[2]))
         saw_carry = true;
      else if (P->op == BI_OPCODE_IADD_U32 && !P->saturate &&
               is_seg_ptr(P->src[0], fau, 1))
         saw_hi_add = true;
      else if (saw_lo_add && P->op == BI_OPCODE_MOV_I32)
         movs_after_lo++;
   }
   CHECK(saw_lo_add && saw_carry && saw_hi_add,
         "%s: missing 64-bit carry instructions (lo=%d carry=%d hi=%d)", name,
         saw_lo_add, saw_carry, saw_hi_add);
   CHECK(movs_after_lo == 0,
         "%s: expected carry sequence fused into addr pair, got %u MOV(s)",
         name, movs_after_lo);

   static const struct {
      const char *label;
      uint32_t base_hi;
      uint32_t base_lo;
      uint32_t offset;
      uint32_t want_hi;
      uint32_t want_lo;
   } cases[] = {
      {"cross_4gib_9800", 0x00000001u, 0xFFFFF000u, 0x9800u, 0x00000002u,
       0x00008800u},
      {"exact_rollover_8000", 0x00000000u, 0xFFFF8000u, 0x8000u, 0x00000001u,
       0x00000000u},
      {"below_boundary_8000", 0x00000005u, 0xFFFF7FFFu, 0x8000u, 0x00000005u,
       0xFFFFFFFFu},
      {"cross_4gib_10000", 0x00000003u, 0xFFFFF000u, 0x10000u, 0x00000004u,
       0x0000F000u},
      {"no_carry_9800", 0x00000003u, 0x00001000u, 0x9800u, 0x00000003u,
       0x0000A800u},
      {"zero_off_near_4gib", 0x00000001u, 0xFFFFF000u, 0x0u, 0x00000001u,
       0xFFFFF000u},
      {"zero_off_max_lo", 0x00000001u, 0xFFFFFFFFu, 0x0u, 0x00000001u,
       0xFFFFFFFFu},
      {"rollover_by_1", 0x00000001u, 0xFFFFFFFFu, 0x1u, 0x00000002u,
       0x00000000u},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); ++c) {
      uint32_t init_regs[64];
      memset(init_regs, 0xA5, sizeof(init_regs));
      init_regs[0] = cases[c].offset;
      init_regs[1] = 0xCAFEBABEu;

      const uint64_t base =
         ((uint64_t)cases[c].base_hi << 32) | (uint64_t)cases[c].base_lo;
      const uint64_t want =
         ((uint64_t)cases[c].want_hi << 32) | (uint64_t)cases[c].want_lo;
      const uint64_t tls_ptr = wls ? 0x000000AA00000000ull : base;
      const uint64_t wls_ptr = wls ? base : 0x000000BB00000000ull;

      uint64_t got_ir = 0, got_bin = 0;
      CHECK(eval_ir_addr_seq_ex(prefix_ir, prefix_n, init_regs, lo.value,
                                hi.value, (int16_t)store->byte_offset, tls_ptr,
                                wls_ptr, &got_ir),
            "%s/%s: IR eval failed", name, cases[c].label);
      CHECK(got_ir == want,
            "%s/%s: IR addr 0x%08x_%08x != want 0x%08x_%08x", name,
            cases[c].label, (uint32_t)(got_ir >> 32), (uint32_t)got_ir,
            cases[c].want_hi, cases[c].want_lo);

      CHECK(eval_packed_addr_seq_ex(prefix_words, prefix_n, init_regs, lo.value,
                                    hi.value, encoded_off, tls_ptr, wls_ptr,
                                    &got_bin),
            "%s/%s: packed eval failed", name, cases[c].label);
      CHECK(got_bin == want,
            "%s/%s: packed addr 0x%08x_%08x != want 0x%08x_%08x", name,
            cases[c].label, (uint32_t)(got_bin >> 32), (uint32_t)got_bin,
            cases[c].want_hi, cases[c].want_lo);
   }

   util_dynarray_fini(&binary);
}

static void
test_handle_segment_const(void *memctx, enum bi_seg seg, unsigned offset)
{
   const bool wls = (seg == BI_SEG_WLS);
   const enum bir_fau fau = wls ? BIR_FAU_WLS_PTR : BIR_FAU_TLS_PTR;
   const unsigned expected_special =
      wls ? VA_FAU_SPECIAL_PAGE_1_WORKGROUP_LOCAL_POINTER
          : VA_FAU_SPECIAL_PAGE_1_THREAD_LOCAL_POINTER;
   char name[96];
   snprintf(name, sizeof(name), "handle_segment_const_%s_0x%x",
            wls ? "wls" : "tls", offset);

   bi_builder *b = valhall_builder(memctx, offset + 4);
   bi_context *ctx = b->shader;

   bi_index val_ssa = bi_mov_i32(b, bi_register(1));
   bi_index addr_lo = bi_imm_u32(offset);
   bi_index addr_hi = bi_zero();
   int16_t imm_off = 0;

   bi_handle_segment(b, &addr_lo, &addr_hi, seg, &imm_off);
   bi_store_i32(b, val_ssa, addr_lo, addr_hi, seg, imm_off);

   va_optimize(ctx);

   struct bi_alloc_config cfg = {0};
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   const unsigned n_words = allocate_and_pack_valhall(ctx, &cfg, &binary, name);
   const uint64_t *code = (const uint64_t *)binary.data;

   const bi_block *entry = list_first_entry(&ctx->blocks, bi_block, link);
   const bi_instr *prefix_ir[16];
   uint64_t prefix_words[16];
   unsigned prefix_n = 0;
   const bi_instr *store = NULL;
   uint64_t store_word = 0;
   unsigned w_idx = 0;

   bi_foreach_instr_in_block(entry, I) {
      if (w_idx >= n_words)
         break;
      const uint64_t pw = code[w_idx++];
      if (I->op == BI_OPCODE_STORE_I32 && I->seg == seg) {
         store = I;
         store_word = pw;
         break;
      }
      if (prefix_n < ARRAY_SIZE(prefix_ir)) {
         prefix_ir[prefix_n] = I;
         prefix_words[prefix_n] = pw;
         prefix_n++;
      }
   }

   CHECK(store != NULL, "%s: missing STORE.i32", name);
   if (!store) {
      util_dynarray_fini(&binary);
      return;
   }

   const int16_t encoded_off = (int16_t)((store_word >> 8) & 0xffffu);

   if (offset < 0x8000) {
      /* int16 范围内：直用段指针 FAU + 硬件 16 位有符号立即数偏移，无额外地址指令 */
      const uint8_t src0 = (uint8_t)(store_word & 0xffu);
      const unsigned fau_page = (unsigned)((store_word >> 57) & 0x3u);

      CHECK(is_seg_ptr(store->src[1], fau, 0) &&
               is_seg_ptr(store->src[2], fau, 1),
            "%s: small const offset did not use direct %s_ptr pair", name,
            wls ? "wls" : "tls");
      CHECK(store->byte_offset == (int32_t)offset &&
               encoded_off == (int16_t)offset,
            "%s: small const offset byte_offset=%d encoded=%d want %u", name,
            store->byte_offset, (int)encoded_off, offset);
      CHECK(fau_page == 1 && (src0 >> 6) == 3 &&
               (((src0 & 0x3fu) - 32u) >> 1) == expected_special &&
               ((src0 & 1u) == 0),
            "%s: packed STORE src0=0x%02x page=%u not %s_ptr", name, src0,
            fau_page, wls ? "wls" : "tls");
   } else {
      /* >= 0x8000 常量偏移：走 IADD_IMM + ICMP_OR + IADD 带进位序列并双路求值 */
      const bi_index lo = store->src[1];
      const bi_index hi = store->src[2];

      CHECK(lo.type == BI_INDEX_REGISTER && hi.type == BI_INDEX_REGISTER &&
               (lo.value & 1) == 0 && hi.value == lo.value + 1,
            "%s: large const seg addr not aligned register pair", name);
      CHECK(store->byte_offset == 0 && encoded_off == 0,
            "%s: large const seg store has non-zero offset %d", name,
            store->byte_offset);

      static const uint64_t test_bases[] = {
         0x00000001FFFFF000ull, /* 跨 4 GiB 进位 */
         0x0000000100001000ull, /* 不进位 */
      };
      for (unsigned t = 0; t < ARRAY_SIZE(test_bases); ++t) {
         const uint64_t base = test_bases[t];
         const uint64_t want = base + (uint64_t)offset;
         const uint64_t tls_ptr = wls ? 0x000000AA00000000ull : base;
         const uint64_t wls_ptr = wls ? base : 0x000000BB00000000ull;

         uint64_t got_ir = 0, got_bin = 0;
         CHECK(eval_ir_addr_seq_ex(prefix_ir, prefix_n, NULL, lo.value,
                                   hi.value, (int16_t)store->byte_offset,
                                   tls_ptr, wls_ptr, &got_ir),
               "%s: IR eval failed", name);
         CHECK(got_ir == want,
               "%s: IR addr 0x%" PRIx64 " != want 0x%" PRIx64, name, got_ir,
               want);

         CHECK(eval_packed_addr_seq_ex(prefix_words, prefix_n, NULL, lo.value,
                                       hi.value, encoded_off, tls_ptr, wls_ptr,
                                       &got_bin),
               "%s: packed eval failed", name);
         CHECK(got_bin == want,
               "%s: packed addr 0x%" PRIx64 " != want 0x%" PRIx64, name,
               got_bin, want);
      }
   }

   util_dynarray_fini(&binary);
}

/* 用例 6：Bifrost（arch = 7）写法不受影响 */
static void
test_bifrost_unchanged(void *memctx)
{
   static const unsigned offsets[] = {0x7ff0, 0x8000, 0x10000};

   for (unsigned i = 0; i < ARRAY_SIZE(offsets); ++i) {
      bi_builder *b = bit_builder(memctx);
      b->shader->arch = 7;

      bi_index val = bi_mov_i32(b, bi_imm_u32(42));
      bi_instr *st = bi_store_tl(b, 32, val, offsets[i], BI_TL_SPILL_LCRA);
      bi_instr *ld =
         bi_load_tl(b, 32, bi_temp(b->shader), offsets[i], BI_TL_SPILL_LCRA);

      CHECK(st->byte_offset == 0 && st->src[1].type == BI_INDEX_CONSTANT &&
               st->src[1].value == offsets[i] && bi_is_null(st->src[2]) == false,
            "bifrost store 0x%x changed", offsets[i]);
      CHECK(ld->byte_offset == 0 && ld->src[0].type == BI_INDEX_CONSTANT &&
               ld->src[0].value == offsets[i],
            "bifrost load 0x%x changed", offsets[i]);

      bi_index seg_lo = bi_imm_u32(offsets[i]);
      bi_index seg_hi = bi_zero();
      int16_t seg_off = 0;
      bi_handle_segment(b, &seg_lo, &seg_hi, BI_SEG_TL, &seg_off);
      CHECK(seg_lo.type == BI_INDEX_CONSTANT && seg_lo.value == offsets[i] &&
               seg_off == 0,
            "bifrost bi_handle_segment 0x%x changed", offsets[i]);
   }
}

int
main(int argc, char **argv)
{
   void *memctx = ralloc_context(NULL);

   /* 可选参数：指定只运行某一个偏移（便于逐个确认 0x8000 / 0x10000 触发断言） */
   if (argc == 2) {
      unsigned off = (unsigned)strtoul(argv[1], NULL, 0);
      test_direct_valhall_offset(memctx, off, 32);
   } else {
      static const unsigned direct_offsets[] = {0x7ff0, 0x8000, 0x9800,
                                                0x10000};
      static const unsigned spill_offsets[] = {0x7ff0, 0x8000, 0x10000};
      static const unsigned seg_const_offsets[] = {0x0, 0x100, 0x7ff0, 0x8000,
                                                   0x9800, 0x10000};
      static const unsigned widths[] = {32, 64, 128};

      for (unsigned i = 0; i < ARRAY_SIZE(direct_offsets); ++i) {
         for (unsigned w = 0; w < ARRAY_SIZE(widths); ++w)
            test_direct_valhall_offset(memctx, direct_offsets[i], widths[w]);
      }

      test_4gib_carry_eval(memctx);

      for (unsigned i = 0; i < ARRAY_SIZE(spill_offsets); ++i) {
         test_ssa_spill_and_mem_phi_at_offset(memctx, spill_offsets[i]);
         test_lcra_spill_at_offset(memctx, spill_offsets[i]);
      }

      test_handle_segment_dynamic(memctx, BI_SEG_TL, true);
      test_handle_segment_dynamic(memctx, BI_SEG_WLS, true);
      test_handle_segment_dynamic(memctx, BI_SEG_WLS, false);

      for (unsigned i = 0; i < ARRAY_SIZE(seg_const_offsets); ++i) {
         test_handle_segment_const(memctx, BI_SEG_TL, seg_const_offsets[i]);
         test_handle_segment_const(memctx, BI_SEG_WLS, seg_const_offsets[i]);
      }

      test_bifrost_unchanged(memctx);
   }

   ralloc_free(memctx);

   if (failures) {
      printf("bifrost_spill_offset_test: FAIL (%d checks failed)\n", failures);
      return 1;
   }

   printf("bifrost_spill_offset_test: PASS (0 checks failed)\n");
   return 0;
}
