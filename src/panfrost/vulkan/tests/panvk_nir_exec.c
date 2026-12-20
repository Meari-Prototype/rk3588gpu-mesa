/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 计算着色器 NIR 的主机解释器，用法与范围见 panvk_nir_exec.h。
 *
 * 执行模型：
 *   - SSA 值按 def 的 index 存在一张表里，每项最多 NIR_MAX_VEC_COMPONENTS 个分量，
 *     每个分量是按位宽截断的 64 位整数（1 位布尔存 0 或 1）；
 *   - 控制流按 NIR 的结构化列表递归执行。phi 在进入块时按"上一个执行完的块"选来源，
 *     同一块里的 phi 先全部读、再全部写；
 *   - ALU 指令与常量折叠走同一个求值函数（nir_eval_const_opcode），位宽的取法照
 *     nir_opt_constant_folding.c 的 nir_try_constant_fold_alu。
 */
// 文档：VK-CMD-CMAT

#include "panvk_nir_exec.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_constant_expressions.h"

enum exec_status {
   EXEC_NEXT,
   EXEC_BREAK,
   EXEC_CONTINUE,
   EXEC_RETURN,
   EXEC_ABORT,
};

struct exec_state {
   uint64_t (*vals)[NIR_MAX_VEC_COMPONENTS];
   unsigned val_count;
   /* 按定义号找解引用指令：cast 的父值可能是另一个解引用（解引用链中间那一节的
    * 值没有算过），求地址时按链再求一次 */
   nir_deref_instr **deref_by_index;
   uint8_t *scratch;
   uint32_t scratch_size;
   uint8_t *shared;
   uint32_t shared_size;

   /* 上一个执行完的块：下一块的 phi 按它选来源 */
   nir_block *last_block;

   uint32_t workgroup_id[3];
   uint32_t local_id[3];
   uint64_t steps;
   /* 本次调用里最外层循环的迭代次数（见 panvk_nir_exec::loop_trips） */
   uint64_t trips;
};

/* 指针的三种落点 */
enum exec_ptr_kind {
   EXEC_PTR_PUSH,
   EXEC_PTR_BINDING,
   EXEC_PTR_GLOBAL,
};

struct exec_ptr {
   enum exec_ptr_kind kind;
   const struct panvk_nir_exec_binding *binding;
   uint64_t addr;
};

static void
exec_error(struct panvk_nir_exec *exec, const char *fmt, ...)
{
   exec->errors++;

   if (exec->errors == 1) {
      va_list ap;

      va_start(ap, fmt);
      vsnprintf(exec->first_error, sizeof(exec->first_error), fmt, ap);
      va_end(ap);
   }
}

static uint64_t
bit_mask(unsigned bit_size)
{
   return bit_size >= 64 ? ~0ull : ((1ull << bit_size) - 1);
}

static uint64_t
src_comp(const struct exec_state *st, nir_src src, unsigned comp)
{
   return st->vals[src.ssa->index][comp];
}

static void
set_def(struct exec_state *st, nir_def *def, const uint64_t *values)
{
   const uint64_t mask = bit_mask(def->bit_size);

   for (unsigned c = 0; c < def->num_components; c++)
      st->vals[def->index][c] = values[c] & mask;
}

/* ===== 内存 ===== */

static uint8_t *
global_ptr(struct panvk_nir_exec *exec, uint64_t addr, uint64_t bytes)
{
   for (unsigned i = 0; i < exec->region_count; i++) {
      const struct panvk_nir_exec_region *r = &exec->regions[i];

      if (addr >= r->base && addr - r->base <= r->size &&
          bytes <= r->size - (addr - r->base))
         return r->data + (addr - r->base);
   }

   return NULL;
}

static const struct panvk_nir_exec_binding *
find_binding(const struct panvk_nir_exec *exec, uint32_t set, uint32_t binding)
{
   for (unsigned i = 0; i < exec->binding_count; i++) {
      if (exec->bindings[i].set == set && exec->bindings[i].binding == binding)
         return &exec->bindings[i];
   }

   return NULL;
}

/* 按分量把内存读成值，或把值写进内存。只认 8、16、32、64 位。 */
static void
read_values(const uint8_t *p, unsigned num_components, unsigned bit_size,
            uint64_t *out)
{
   const unsigned bytes = bit_size / 8;

   for (unsigned c = 0; c < num_components; c++) {
      uint64_t v = 0;

      memcpy(&v, p + c * bytes, bytes);
      out[c] = v;
   }
}

static void
write_values(uint8_t *p, unsigned num_components, unsigned bit_size,
             const uint64_t *values, unsigned write_mask)
{
   const unsigned bytes = bit_size / 8;

   for (unsigned c = 0; c < num_components; c++) {
      if (write_mask & (1u << c))
         memcpy(p + c * bytes, &values[c], bytes);
   }
}

static bool
check_mem_bit_size(struct panvk_nir_exec *exec, unsigned bit_size,
                   const char *what)
{
   if (bit_size == 8 || bit_size == 16 || bit_size == 32 || bit_size == 64)
      return true;

   exec_error(exec, "%s with %u-bit values is not supported", what, bit_size);
   return false;
}

/* 暂存区的一次访问：越界时记一次错误，返回 NULL，调用方读回 0、写丢弃。 */
static uint8_t *
scratch_ptr(struct panvk_nir_exec *exec, struct exec_state *st,
            uint64_t offset, uint64_t bytes, const char *what)
{
   if (offset + bytes > st->scratch_size) {
      exec->scratch_oob++;
      exec_error(exec,
                 "%s of %u byte(s) at scratch offset %" PRIu64
                 " is outside the %u declared byte(s)",
                 what, (unsigned)bytes, offset, st->scratch_size);
      return NULL;
   }

   if (offset + bytes > exec->scratch_high)
      exec->scratch_high = (uint32_t)(offset + bytes);

   /* 栈窗口内的高水位：窗口整个包含这次访问时才算 */
   if (exec->stack_hi != 0 && offset + bytes <= exec->stack_hi &&
       offset + bytes > exec->stack_high)
      exec->stack_high = (uint32_t)(offset + bytes);

   return st->scratch + offset;
}

/* 共享内存的一次访问：越界时记一次错误，返回 NULL，调用方读回 0、写丢弃。 */
static uint8_t *
shared_ptr(struct panvk_nir_exec *exec, struct exec_state *st,
           uint64_t offset, uint64_t bytes, const char *what)
{
   if (offset + bytes > st->shared_size) {
      exec->shared_oob++;
      exec_error(exec,
                 "%s of %u byte(s) at shared offset %" PRIu64
                 " is outside the %u declared byte(s)",
                 what, (unsigned)bytes, offset, st->shared_size);
      return NULL;
   }

   return st->shared + offset;
}

/* ===== deref ===== */

static bool
eval_deref(struct panvk_nir_exec *exec, struct exec_state *st,
           nir_deref_instr *deref, struct exec_ptr *ptr);

/* 一个全局地址的来源：父值是算好的 SSA 时就是它的值；父值是另一个解引用时（例如
 * "把指针解引用成结构、取字段、再转成 uint*" 的链）按链求地址，中间那一节没有算过
 * 的值。 */
static bool
eval_global_addr_src(struct panvk_nir_exec *exec, struct exec_state *st,
                     nir_src src, uint64_t *addr)
{
   nir_deref_instr *deref = st->deref_by_index[src.ssa->index];

   if (deref != NULL) {
      struct exec_ptr parent;

      if (!eval_deref(exec, st, deref, &parent))
         return false;

      if (parent.kind != EXEC_PTR_GLOBAL) {
         exec_error(exec, "a global deref chain goes through a pointer that is "
                          "not a global address (kind %d)", (int)parent.kind);
         return false;
      }

      *addr = parent.addr;
      return true;
   }

   *addr = src_comp(st, src, 0);
   return true;
}

static bool
eval_deref(struct panvk_nir_exec *exec, struct exec_state *st,
           nir_deref_instr *deref, struct exec_ptr *ptr)
{
   switch (deref->deref_type) {
   case nir_deref_type_var:
      if (deref->var->data.mode == nir_var_mem_push_const) {
         *ptr = (struct exec_ptr){.kind = EXEC_PTR_PUSH, .addr = 0};
         return true;
      }

      exec_error(exec, "deref of variable '%s' in mode 0x%x is not supported",
                 deref->var->name ? deref->var->name : "(null)",
                 (unsigned)deref->var->data.mode);
      return false;

   case nir_deref_type_cast:
      if (nir_deref_mode_is(deref, nir_var_mem_ssbo) ||
          nir_deref_mode_is(deref, nir_var_mem_ubo)) {
         const nir_def *parent = deref->parent.ssa;
         uint32_t set, binding;

         if (parent->num_components >= 2) {
            set = (uint32_t)src_comp(st, deref->parent, 0);
            binding = (uint32_t)src_comp(st, deref->parent, 1);
         } else {
            const uint64_t v = src_comp(st, deref->parent, 0);

            set = (uint32_t)(v >> 48);
            binding = (uint32_t)((v >> 32) & 0xffff);
         }

         const struct panvk_nir_exec_binding *b =
            find_binding(exec, set, binding);

         if (b == NULL || b->data == NULL) {
            exec_error(exec, "buffer deref of set %u binding %u has no buffer",
                       set, binding);
            return false;
         }

         *ptr = (struct exec_ptr){.kind = EXEC_PTR_BINDING, .binding = b};
         return true;
      }

      if (nir_deref_mode_is_one_of(deref, nir_var_mem_global |
                                             nir_var_mem_constant)) {
         uint64_t addr;

         if (!eval_global_addr_src(exec, st, deref->parent, &addr))
            return false;

         *ptr = (struct exec_ptr){.kind = EXEC_PTR_GLOBAL, .addr = addr};
         return true;
      }

      exec_error(exec, "cast deref in mode 0x%x is not supported",
                 (unsigned)deref->modes);
      return false;

   case nir_deref_type_struct: {
      nir_deref_instr *parent = nir_deref_instr_parent(deref);

      if (!eval_deref(exec, st, parent, ptr))
         return false;

      ptr->addr += glsl_get_struct_field_offset(parent->type, deref->strct.index);
      return true;
   }

   case nir_deref_type_array:
   case nir_deref_type_ptr_as_array: {
      nir_deref_instr *parent = nir_deref_instr_parent(deref);

      if (parent == NULL || !eval_deref(exec, st, parent, ptr))
         return false;

      const unsigned bits = deref->arr.index.ssa->bit_size;
      int64_t index = (int64_t)src_comp(st, deref->arr.index, 0);

      if (bits < 64)
         index = (int64_t)(index << (64 - bits)) >> (64 - bits);

      ptr->addr += (uint64_t)(index * (int64_t)nir_deref_instr_array_stride(deref));
      return true;
   }

   default:
      exec_error(exec, "deref type %d is not supported", (int)deref->deref_type);
      return false;
   }
}

static uint8_t *
deref_bytes(struct panvk_nir_exec *exec, const struct exec_ptr *ptr,
            uint64_t bytes)
{
   switch (ptr->kind) {
   case EXEC_PTR_PUSH:
      if (ptr->addr + bytes > PANVK_NIR_EXEC_PUSH_SIZE)
         break;
      return exec->push + ptr->addr;
   case EXEC_PTR_BINDING:
      if (ptr->addr + bytes > ptr->binding->size)
         break;
      return ptr->binding->data + ptr->addr;
   case EXEC_PTR_GLOBAL: {
      /* 全局地址落在每一段内存之外时同样记一次错误：load_global 与 store_global 的
       * 同一情形已经记了，解引用这一条路不能静默返回空。 */
      uint8_t *p = global_ptr(exec, ptr->addr, bytes);

      if (p == NULL) {
         exec_error(exec, "global deref access of %u byte(s) at 0x%" PRIx64
                          " is outside every memory region",
                    (unsigned)bytes, ptr->addr);
      }
      return p;
   }
   }

   exec_error(exec, "deref access of %u byte(s) at 0x%" PRIx64
                    " (kind %d) is out of bounds",
              (unsigned)bytes, ptr->addr, (int)ptr->kind);
   return NULL;
}

/* ===== 指令 ===== */

static bool
exec_alu(struct panvk_nir_exec *exec, struct exec_state *st, nir_alu_instr *alu)
{
   const nir_op_info *info = &nir_op_infos[alu->op];
   nir_const_value src[NIR_ALU_MAX_INPUTS][NIR_MAX_VEC_COMPONENTS];
   nir_const_value *srcs[NIR_ALU_MAX_INPUTS];
   nir_const_value dest[NIR_MAX_VEC_COMPONENTS];
   unsigned bit_size = 0;

   if (!nir_alu_type_get_type_size(info->output_type))
      bit_size = alu->def.bit_size;

   for (unsigned i = 0; i < info->num_inputs; i++) {
      if (bit_size == 0 && !nir_alu_type_get_type_size(info->input_types[i]))
         bit_size = alu->src[i].src.ssa->bit_size;

      memset(src[i], 0, sizeof(src[i]));
      for (unsigned j = 0; j < nir_ssa_alu_instr_src_components(alu, i); j++)
         src[i][j].u64 = src_comp(st, alu->src[i].src, alu->src[i].swizzle[j]);

      srcs[i] = src[i];
   }

   if (bit_size == 0)
      bit_size = 32;

   memset(dest, 0, sizeof(dest));
   nir_eval_const_opcode(alu->op, dest, NULL, alu->def.num_components, bit_size,
                         srcs, exec->shader->info.float_controls_execution_mode);

   uint64_t values[NIR_MAX_VEC_COMPONENTS];

   for (unsigned c = 0; c < alu->def.num_components; c++)
      values[c] = alu->def.bit_size == 1 ? (dest[c].b ? 1 : 0) : dest[c].u64;

   set_def(st, &alu->def, values);
   return true;
}

static bool
exec_intrinsic(struct panvk_nir_exec *exec, struct exec_state *st,
               nir_intrinsic_instr *intr)
{
   uint64_t values[NIR_MAX_VEC_COMPONENTS] = {0};

   switch (intr->intrinsic) {
   case nir_intrinsic_load_scratch: {
      const unsigned bit_size = intr->def.bit_size;

      exec->scratch_loads++;

      if (!check_mem_bit_size(exec, bit_size, "load_scratch"))
         return false;

      const uint64_t bytes = intr->def.num_components * (bit_size / 8);
      const uint8_t *p = scratch_ptr(exec, st, src_comp(st, intr->src[0], 0),
                                     bytes, "load_scratch");

      if (p != NULL)
         read_values(p, intr->def.num_components, bit_size, values);

      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_store_scratch: {
      const nir_def *value = intr->src[0].ssa;

      exec->scratch_stores++;

      if (!check_mem_bit_size(exec, value->bit_size, "store_scratch"))
         return false;

      const uint64_t bytes = value->num_components * (value->bit_size / 8);
      uint8_t *p = scratch_ptr(exec, st, src_comp(st, intr->src[1], 0), bytes,
                               "store_scratch");

      if (p != NULL)
         write_values(p, value->num_components, value->bit_size,
                      st->vals[value->index], nir_intrinsic_write_mask(intr));
      return true;
   }

   case nir_intrinsic_load_shared: {
      const unsigned bit_size = intr->def.bit_size;

      if (!check_mem_bit_size(exec, bit_size, "load_shared"))
         return false;

      const uint64_t bytes = intr->def.num_components * (bit_size / 8);
      const uint64_t offset =
         (uint64_t)nir_intrinsic_base(intr) + src_comp(st, intr->src[0], 0);
      const uint8_t *p = shared_ptr(exec, st, offset, bytes, "load_shared");

      if (p != NULL)
         read_values(p, intr->def.num_components, bit_size, values);

      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_store_shared: {
      const nir_def *value = intr->src[0].ssa;

      if (!check_mem_bit_size(exec, value->bit_size, "store_shared"))
         return false;

      const uint64_t bytes = value->num_components * (value->bit_size / 8);
      const uint64_t offset =
         (uint64_t)nir_intrinsic_base(intr) + src_comp(st, intr->src[1], 0);
      uint8_t *p = shared_ptr(exec, st, offset, bytes, "store_shared");

      if (p != NULL)
         write_values(p, value->num_components, value->bit_size,
                      st->vals[value->index], nir_intrinsic_write_mask(intr));
      return true;
   }

   case nir_intrinsic_load_local_invocation_index: {
      const uint16_t *wg = exec->shader->info.workgroup_size;

      values[0] = st->local_id[0] +
                  (uint64_t)wg[0] * (st->local_id[1] + (uint64_t)wg[1] * st->local_id[2]);
      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_load_global:
   case nir_intrinsic_load_global_constant: {
      const unsigned bit_size = intr->def.bit_size;

      if (!check_mem_bit_size(exec, bit_size, "load_global"))
         return false;

      const uint64_t addr = src_comp(st, intr->src[0], 0);
      const uint64_t bytes = intr->def.num_components * (bit_size / 8);
      const uint8_t *p = global_ptr(exec, addr, bytes);

      if (p == NULL) {
         exec_error(exec, "load_global of %u byte(s) at 0x%" PRIx64
                          " is outside every memory region",
                    (unsigned)bytes, addr);
         return false;
      }

      read_values(p, intr->def.num_components, bit_size, values);
      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_store_global: {
      const nir_def *value = intr->src[0].ssa;

      if (!check_mem_bit_size(exec, value->bit_size, "store_global"))
         return false;

      const uint64_t addr = src_comp(st, intr->src[1], 0);
      const uint64_t bytes = value->num_components * (value->bit_size / 8);
      uint8_t *p = global_ptr(exec, addr, bytes);

      if (p == NULL) {
         exec_error(exec, "store_global of %u byte(s) at 0x%" PRIx64
                          " is outside every memory region",
                    (unsigned)bytes, addr);
         return false;
      }

      write_values(p, value->num_components, value->bit_size,
                   st->vals[value->index], nir_intrinsic_write_mask(intr));
      return true;
   }

   case nir_intrinsic_load_push_constant: {
      const unsigned bit_size = intr->def.bit_size;

      if (!check_mem_bit_size(exec, bit_size, "load_push_constant"))
         return false;

      const uint64_t offset =
         nir_intrinsic_base(intr) + src_comp(st, intr->src[0], 0);
      const uint64_t bytes = intr->def.num_components * (bit_size / 8);

      if (offset + bytes > PANVK_NIR_EXEC_PUSH_SIZE) {
         exec_error(exec, "load_push_constant at %" PRIu64 " is out of bounds",
                    offset);
         return false;
      }

      read_values(exec->push + offset, intr->def.num_components, bit_size,
                  values);
      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_load_workgroup_id:
   case nir_intrinsic_load_base_workgroup_id:
   case nir_intrinsic_load_num_workgroups:
   case nir_intrinsic_load_local_invocation_id: {
      const uint32_t *ids =
         intr->intrinsic == nir_intrinsic_load_workgroup_id ? st->workgroup_id
         : intr->intrinsic == nir_intrinsic_load_base_workgroup_id
            ? exec->base_workgroup_id
         : intr->intrinsic == nir_intrinsic_load_num_workgroups
            ? exec->num_workgroups
            : st->local_id;

      for (unsigned c = 0; c < intr->def.num_components && c < 3; c++)
         values[c] = ids[c];

      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_vulkan_resource_index: {
      const uint32_t set = nir_intrinsic_desc_set(intr);
      const uint32_t binding = nir_intrinsic_binding(intr);
      const uint64_t index = src_comp(st, intr->src[0], 0);

      if (intr->def.num_components >= 2) {
         values[0] = set;
         values[1] = binding;
         if (intr->def.num_components >= 3)
            values[2] = index;
      } else {
         values[0] = ((uint64_t)set << 48) | ((uint64_t)binding << 32) |
                     (index & 0xffffffffu);
      }

      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_load_vulkan_descriptor: {
      const nir_def *index = intr->src[0].ssa;
      uint32_t set, binding;

      if (index->num_components >= 2) {
         set = (uint32_t)src_comp(st, intr->src[0], 0);
         binding = (uint32_t)src_comp(st, intr->src[0], 1);
      } else {
         const uint64_t v = src_comp(st, intr->src[0], 0);

         set = (uint32_t)(v >> 48);
         binding = (uint32_t)((v >> 32) & 0xffff);
      }

      const struct panvk_nir_exec_binding *b = find_binding(exec, set, binding);

      if (b == NULL) {
         exec_error(exec, "descriptor set %u binding %u is not bound", set,
                    binding);
         return false;
      }

      if (b->data == NULL) {
         /* 加速结构：描述符就是它的 GPU 地址 */
         values[0] = b->address;
         if (intr->def.num_components == 2 && intr->def.bit_size == 32) {
            values[0] = b->address & 0xffffffffu;
            values[1] = b->address >> 32;
         }
      } else {
         for (unsigned c = 0; c < intr->def.num_components; c++)
            values[c] = src_comp(st, intr->src[0], c);
      }

      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_load_deref: {
      struct exec_ptr ptr;
      const unsigned bit_size = intr->def.bit_size;

      if (!check_mem_bit_size(exec, bit_size, "load_deref") ||
          !eval_deref(exec, st, nir_src_as_deref(intr->src[0]), &ptr))
         return false;

      const uint64_t bytes = intr->def.num_components * (bit_size / 8);
      const uint8_t *p = deref_bytes(exec, &ptr, bytes);

      if (p == NULL)
         return false;

      read_values(p, intr->def.num_components, bit_size, values);
      set_def(st, &intr->def, values);
      return true;
   }

   case nir_intrinsic_store_deref: {
      struct exec_ptr ptr;
      const nir_def *value = intr->src[1].ssa;

      if (!check_mem_bit_size(exec, value->bit_size, "store_deref") ||
          !eval_deref(exec, st, nir_src_as_deref(intr->src[0]), &ptr))
         return false;

      const uint64_t bytes = value->num_components * (value->bit_size / 8);
      uint8_t *p = deref_bytes(exec, &ptr, bytes);

      if (p == NULL)
         return false;

      write_values(p, value->num_components, value->bit_size,
                   st->vals[value->index], nir_intrinsic_write_mask(intr));
      return true;
   }

   default:
      exec_error(exec, "intrinsic %s is not supported",
                 nir_intrinsic_infos[intr->intrinsic].name);
      return false;
   }
}

/* 一个块：先按上一块选 phi 的来源，再逐条执行，块末的跳转决定返回的状态。 */
static enum exec_status
exec_block(struct panvk_nir_exec *exec, struct exec_state *st, nir_block *block)
{
   uint64_t phi_values[64][NIR_MAX_VEC_COMPONENTS];
   nir_phi_instr *phis[64];
   unsigned phi_count = 0;

   nir_foreach_phi(phi, block) {
      if (phi_count == ARRAY_SIZE(phis)) {
         exec_error(exec, "block %u has more than %u phis", block->index,
                    (unsigned)ARRAY_SIZE(phis));
         return EXEC_ABORT;
      }

      nir_phi_src *chosen = NULL;

      nir_foreach_phi_src(phi_src, phi) {
         if (phi_src->pred == st->last_block) {
            chosen = phi_src;
            break;
         }
      }

      if (chosen == NULL) {
         exec_error(exec, "phi in block %u has no source for predecessor %d",
                    block->index,
                    st->last_block ? (int)st->last_block->index : -1);
         return EXEC_ABORT;
      }

      memcpy(phi_values[phi_count], st->vals[chosen->src.ssa->index],
             sizeof(phi_values[0]));
      phis[phi_count++] = phi;
   }

   for (unsigned i = 0; i < phi_count; i++)
      set_def(st, &phis[i]->def, phi_values[i]);

   enum exec_status status = EXEC_NEXT;

   nir_foreach_instr(instr, block) {
      if (instr->type == nir_instr_type_phi)
         continue;

      if (++st->steps > exec->max_steps) {
         exec_error(exec, "invocation exceeded %" PRIu64 " instructions",
                    exec->max_steps);
         return EXEC_ABORT;
      }

      bool ok = true;

      switch (instr->type) {
      case nir_instr_type_alu:
         ok = exec_alu(exec, st, nir_instr_as_alu(instr));
         break;
      case nir_instr_type_intrinsic:
         ok = exec_intrinsic(exec, st, nir_instr_as_intrinsic(instr));
         break;
      case nir_instr_type_load_const: {
         nir_load_const_instr *lc = nir_instr_as_load_const(instr);
         uint64_t values[NIR_MAX_VEC_COMPONENTS];

         for (unsigned c = 0; c < lc->def.num_components; c++)
            values[c] = lc->def.bit_size == 1 ? (lc->value[c].b ? 1 : 0)
                                              : lc->value[c].u64;

         set_def(st, &lc->def, values);
         break;
      }
      case nir_instr_type_undef: {
         nir_undef_instr *undef = nir_instr_as_undef(instr);
         const uint64_t zero[NIR_MAX_VEC_COMPONENTS] = {0};

         set_def(st, &undef->def, zero);
         break;
      }
      case nir_instr_type_deref:
         /* deref 在使用处按链求值 */
         break;
      case nir_instr_type_jump:
         switch (nir_instr_as_jump(instr)->type) {
         case nir_jump_break:
            status = EXEC_BREAK;
            break;
         case nir_jump_continue:
            status = EXEC_CONTINUE;
            break;
         case nir_jump_return:
         case nir_jump_halt:
            status = EXEC_RETURN;
            break;
         default:
            exec_error(exec, "jump type %d is not supported",
                       (int)nir_instr_as_jump(instr)->type);
            ok = false;
            break;
         }
         break;
      default:
         exec_error(exec, "instruction type %d is not supported",
                    (int)instr->type);
         ok = false;
         break;
      }

      if (!ok)
         return EXEC_ABORT;
   }

   st->last_block = block;
   return status;
}

static enum exec_status
exec_cf_list(struct panvk_nir_exec *exec, struct exec_state *st,
             struct exec_list *list)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      enum exec_status status = EXEC_NEXT;

      switch (node->type) {
      case nir_cf_node_block:
         status = exec_block(exec, st, nir_cf_node_as_block(node));
         break;

      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);
         const bool cond = src_comp(st, nif->condition, 0) != 0;

         status = exec_cf_list(exec, st, cond ? &nif->then_list : &nif->else_list);
         break;
      }

      case nir_cf_node_loop: {
         nir_loop *loop = nir_cf_node_as_loop(node);
         /* 不在别的循环里的循环按"趟"计（光追的调度循环就是这样一层）。只能看父链上
          * 有没有循环，不能看"父节点是函数"：nir_lower_returns 会把提前返回之后的代码
          * 包进 if 里，调度循环的父节点因此常常是一个 if。 */
         bool outermost = true;

         for (const nir_cf_node *p = loop->cf_node.parent; p != NULL;
              p = p->parent) {
            if (p->type == nir_cf_node_loop) {
               outermost = false;
               break;
            }
         }

         for (;;) {
            if (outermost)
               st->trips++;

            status = exec_cf_list(exec, st, &loop->body);

            if (status == EXEC_BREAK) {
               status = EXEC_NEXT;
               break;
            }

            if (status == EXEC_RETURN || status == EXEC_ABORT)
               break;

            if (nir_loop_has_continue_construct(loop)) {
               status = exec_cf_list(exec, st, &loop->continue_list);

               if (status == EXEC_RETURN || status == EXEC_ABORT)
                  break;
            }
         }
         break;
      }

      default:
         exec_error(exec, "control flow node type %d is not supported",
                    (int)node->type);
         return EXEC_ABORT;
      }

      if (status != EXEC_NEXT)
         return status;
   }

   return EXEC_NEXT;
}

bool
panvk_nir_exec_init(struct panvk_nir_exec *exec)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(exec->shader);
   struct exec_state *st = calloc(1, sizeof(*st));

   if (st == NULL)
      return false;

   nir_index_ssa_defs(impl);
   nir_index_blocks(impl);

   st->val_count = impl->ssa_alloc;
   st->vals = calloc(MAX2(st->val_count, 1), sizeof(st->vals[0]));
   st->deref_by_index =
      calloc(MAX2(st->val_count, 1), sizeof(st->deref_by_index[0]));
   st->scratch_size = exec->shader->scratch_size;
   st->scratch = malloc(MAX2(st->scratch_size, 1));
   st->shared_size = exec->shader->info.shared_size;
   st->shared = malloc(MAX2(st->shared_size, 1));

   if (st->vals == NULL || st->deref_by_index == NULL || st->scratch == NULL ||
       st->shared == NULL) {
      free(st->vals);
      free(st->deref_by_index);
      free(st->scratch);
      free(st->shared);
      free(st);
      return false;
   }

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_deref)
            continue;

         nir_deref_instr *deref = nir_instr_as_deref(instr);

         st->deref_by_index[deref->def.index] = deref;
      }
   }

   if (exec->max_steps == 0)
      exec->max_steps = 10000000;

   exec->priv = st;
   return true;
}

bool
panvk_nir_exec_invocation(struct panvk_nir_exec *exec,
                          const uint32_t workgroup_id[3],
                          const uint32_t local_id[3])
{
   struct exec_state *st = exec->priv;
   const uint32_t errors = exec->errors;

   memcpy(st->workgroup_id, workgroup_id, sizeof(st->workgroup_id));
   memcpy(st->local_id, local_id, sizeof(st->local_id));
   memset(st->scratch, exec->scratch_fill, MAX2(st->scratch_size, 1));
   memset(st->shared, exec->scratch_fill, MAX2(st->shared_size, 1));
   memset(st->vals, 0, MAX2(st->val_count, 1) * sizeof(st->vals[0]));
   st->last_block = NULL;
   st->steps = 0;
   st->trips = 0;

   const enum exec_status status = exec_cf_list(
      exec, st, &nir_shader_get_entrypoint(exec->shader)->body);

   exec->steps += st->steps;
   exec->loop_trips += st->trips;
   exec->max_loop_trips = MAX2(exec->max_loop_trips, (uint32_t)st->trips);

   return status != EXEC_ABORT && exec->errors == errors;
}

void
panvk_nir_exec_finish(struct panvk_nir_exec *exec)
{
   struct exec_state *st = exec->priv;

   if (st == NULL)
      return;

   free(st->vals);
   free(st->deref_by_index);
   free(st->scratch);
   free(st->shared);
   free(st);
   exec->priv = NULL;
}
