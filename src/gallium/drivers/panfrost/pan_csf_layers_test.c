/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 分层渲染两段命令流循环（pan_csf_layers.h）的主机单测，按 v10 编。
 *
 * 主机上没有 CSF 硬件。这里用 cs_builder 把循环发进内存里的命令流，再用一个小解释器
 * 逐条执行。解释器只认 MOVE32、MOVE48、ADD_IMMEDIATE32、ADD_IMMEDIATE64、BRANCH、
 * RUN_IDVS、LOAD_MULTIPLE、FINISH_FRAGMENT、HEAP_OPERATION、WAIT 与 NOP，按 v10.xml 的
 * 字段改寄存器与跳转：BRANCH 的目标是下一条指令加偏移，条件是 32 位寄存器与 0 的
 * 有符号比较。遇到其它指令判失败。
 *
 * RUN_IDVS 发出时硬件从 staging 寄存器（v10 是 r0～r60）取地址，解释器在每条 RUN_IDVS
 * 记下当时的 r0～r60。判据：
 *   - RUN_IDVS 的条数等于 tiler 描述符个数，第 i 条发出时 TILER_CTX 指向第 i 个描述符，
 *     循环后 TILER_CTX 拨回第一个；
 *   - 每条 RUN_IDVS 发出时，TILER_CTX 以外的 staging 寄存器都与循环前填入的值相同，
 *     其中包括位置着色器的程序描述符地址（r16～r17，VERTEX_POS_SPD）；
 *   - 跨循环存活的 r64～r67（间接绘制的地址、计数与绘制号）与 r76～r77（tiler OOM
 *     上下文）不变；
 *   - 片元作业末尾：逐个从第 i 个描述符的第 40 字节读四个字，FINISH_FRAGMENT 的条数
 *     等于描述符个数。多个描述符时这些 FINISH_FRAGMENT 都不记片元完成，最后的
 *     HEAP_OPERATION 记一次；一个描述符时那一条 FINISH_FRAGMENT 记片元完成，没有
 *     HEAP_OPERATION。
 *
 * 对照：test_counter_in_staging_reg() 按同样的循环、计数改放 r17 发一遍，解释器算出的
 * 位置着色器程序描述符地址必须等于开发板的 MMU 故障地址。这一项证明解释器能看出计数
 * 改写 staging 寄存器的后果，也把开发板上的故障地址在主机上复现出来。
 *
 * 输入：
 *   - 位置着色器的程序描述符地址 0x29140（ARM64 探针进程）与 0x1f3140（x64、x86 探针
 *     进程），开发板实测：取自 fl11probe -opt 的 opt_rtidx_gs 绘制时 MMU 报的故障地址
 *     0x200029140 与 0x2001f3140 的低 32 位；故障地址的高 32 位 2 等于 16 层的 tiler
 *     描述符个数；
 *   - 层数 1、8（一个描述符），9（opt_rtidx_cube），16（opt_rtidx_gs、opt_vprt_vs、
 *     opt_vprt_ds），256（opt_rtidx_gs 的 256 层，批次层数的上限）；
 *   - tiler 描述符数组的地址与其余 staging 寄存器的值是设想值：每个寄存器填互不相同的
 *     记号，以便看出哪一个被改写。
 * 文档：D11-OPT-VPRT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_clear_layers.h"
#include "pan_csf_layers.h"
#include "pan_viewport_array.h"
#include "pan_ir_fbd.h"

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

/* 与开发板的寄存器文件一致：96 个 32 位寄存器，最后 4 个留给内核。 */
#define NR_REGS        96
#define NR_KERNEL_REGS 4

/* v10 RUN_IDVS 的 staging 寄存器 r0～r60。 */
#define IDVS_SR_COUNT (MALI_IDVS_SR_PRIMITIVE_SIZE + 1)

#define MAX_INSTRS 1024
#define MAX_EVENTS 256

#define POS_SPD_LO MALI_IDVS_SR_VERTEX_POS_SPD
#define POS_SPD_HI (MALI_IDVS_SR_VERTEX_POS_SPD + 1)
#define TILER_LO   MALI_IDVS_SR_TILER_CTX
#define TILER_HI   (MALI_IDVS_SR_TILER_CTX + 1)

/* 设想的 tiler 描述符数组地址（批内存池里，按 64 字节对齐）。 */
#define TILER_DESC_BASE 0x157c80ull

/* 跨循环存活的寄存器：间接绘制的 r64～r67 与 tiler OOM 上下文 r76～r77。 */
static const unsigned live_regs[] = {64, 65, 66, 67, 76, 77};

struct sim_mem_region {
   uint64_t gpu_addr;
   void *cpu_ptr;
   size_t size;
};

struct sim {
   uint32_t r[NR_REGS];

   unsigned idvs_count;
   uint32_t idvs_sr[MAX_EVENTS][IDVS_SR_COUNT];

   unsigned load_count;
   uint64_t load_addr[MAX_EVENTS];

   unsigned finish_count;
   bool finish_inc[MAX_EVENTS];
   uint64_t finish_first_chunk[MAX_EVENTS];
   uint64_t finish_last_chunk[MAX_EVENTS];

   unsigned heap_op_count;

   unsigned frag_count;
   uint64_t frag_fbd[MAX_EVENTS];
   uint32_t frag_bbox_min[MAX_EVENTS];
   uint32_t frag_bbox_max[MAX_EVENTS];

   struct sim_mem_region mem_regions[4];
   unsigned mem_region_count;

   bool bad;
};

static void
sim_add_region(struct sim *s, uint64_t gpu_addr, void *cpu_ptr, size_t size)
{
   assert(s->mem_region_count < sizeof(s->mem_regions) / sizeof(s->mem_regions[0]));
   s->mem_regions[s->mem_region_count++] = (struct sim_mem_region){
      .gpu_addr = gpu_addr,
      .cpu_ptr = cpu_ptr,
      .size = size,
   };
}

static void *
sim_resolve_addr(struct sim *s, uint64_t addr, size_t size)
{
   for (unsigned i = 0; i < s->mem_region_count; i++) {
      if (addr >= s->mem_regions[i].gpu_addr &&
          addr + size <= s->mem_regions[i].gpu_addr + s->mem_regions[i].size) {
         return (uint8_t *)s->mem_regions[i].cpu_ptr +
                (addr - s->mem_regions[i].gpu_addr);
      }
   }
   return NULL;
}

static uint64_t
sim_reg64(const struct sim *s, unsigned reg)
{
   return s->r[reg] | ((uint64_t)s->r[reg + 1] << 32);
}

static void
sim_set64(struct sim *s, unsigned reg, uint64_t v)
{
   s->r[reg] = (uint32_t)v;
   s->r[reg + 1] = (uint32_t)(v >> 32);
}

static bool
sim_cond(enum mali_cs_condition cond, int32_t v)
{
   switch (cond) {
   case MALI_CS_CONDITION_LEQUAL:
      return v <= 0;
   case MALI_CS_CONDITION_GREATER:
      return v > 0;
   case MALI_CS_CONDITION_EQUAL:
      return v == 0;
   case MALI_CS_CONDITION_NEQUAL:
      return v != 0;
   case MALI_CS_CONDITION_LESS:
      return v < 0;
   case MALI_CS_CONDITION_GEQUAL:
      return v >= 0;
   case MALI_CS_CONDITION_ALWAYS:
      return true;
   default:
      return false;
   }
}

static void
sim_run(struct sim *s, const uint64_t *instrs, unsigned count)
{
   unsigned pc = 0;
   unsigned steps = 0;

   while (pc < count && !s->bad) {
      const uint64_t *ins = &instrs[pc];
      unsigned next = pc + 1;

      if (++steps > 100000) {
         CHECK(false, "interpreter: more than 100000 steps, loop does not end");
         s->bad = true;
         break;
      }

      pan_cast_and_unpack(ins, CS_BASE, base);

      switch (base.opcode) {
      case MALI_CS_OPCODE_NOP:
      case MALI_CS_OPCODE_WAIT:
      case MALI_CS_OPCODE_SET_SB_ENTRY:
         break;
      case MALI_CS_OPCODE_MOVE32: {
         pan_cast_and_unpack(ins, CS_MOVE32, I);
         s->r[I.destination] = (uint32_t)I.immediate;
         break;
      }
      case MALI_CS_OPCODE_MOVE48: {
         pan_cast_and_unpack(ins, CS_MOVE48, I);
         sim_set64(s, I.destination, I.immediate);
         break;
      }
      case MALI_CS_OPCODE_ADD_IMMEDIATE32: {
         pan_cast_and_unpack(ins, CS_ADD_IMM32, I);
         s->r[I.destination] = s->r[I.source] + (uint32_t)I.immediate;
         break;
      }
      case MALI_CS_OPCODE_ADD_IMMEDIATE64: {
         pan_cast_and_unpack(ins, CS_ADD_IMM64, I);
         sim_set64(s, I.destination,
                   sim_reg64(s, I.source) + (uint64_t)(int64_t)I.immediate);
         break;
      }
      case MALI_CS_OPCODE_BRANCH: {
         pan_cast_and_unpack(ins, CS_BRANCH, I);
         if (sim_cond(I.condition, (int32_t)s->r[I.value]))
            next = pc + 1 + I.offset;
         break;
      }
      case MALI_CS_OPCODE_RUN_IDVS:
         if (s->idvs_count < MAX_EVENTS)
            memcpy(s->idvs_sr[s->idvs_count], s->r, sizeof(s->idvs_sr[0]));
         s->idvs_count++;
         break;
      case MALI_CS_OPCODE_LOAD_MULTIPLE: {
         pan_cast_and_unpack(ins, CS_LOAD_MULTIPLE, I);
         uint64_t addr =
            sim_reg64(s, I.address) + (uint64_t)(int64_t)I.offset;
         if (s->load_count < MAX_EVENTS)
            s->load_addr[s->load_count] = addr;
         s->load_count++;
         for (unsigned i = 0; i < 16; i++) {
            if (I.mask & (1u << i)) {
               uint32_t val = 0xc0de0000u | i;
               const uint32_t *p = sim_resolve_addr(s, addr + i * 4, 4);
               if (p)
                  val = *p;
               s->r[I.base_register + i] = val;
            }
         }
         break;
      }
      case MALI_CS_OPCODE_STORE_MULTIPLE: {
         pan_cast_and_unpack(ins, CS_STORE_MULTIPLE, I);
         uint64_t addr =
            sim_reg64(s, I.address) + (uint64_t)(int64_t)I.offset;
         for (unsigned i = 0; i < 16; i++) {
            if (I.mask & (1u << i)) {
               uint32_t *p = sim_resolve_addr(s, addr + i * 4, 4);
               if (p)
                  *p = s->r[I.base_register + i];
            }
         }
         break;
      }
      case MALI_CS_OPCODE_RUN_FRAGMENT: {
         if (s->frag_count < MAX_EVENTS) {
            s->frag_fbd[s->frag_count] = sim_reg64(s, 40);
            s->frag_bbox_min[s->frag_count] = s->r[42];
            s->frag_bbox_max[s->frag_count] = s->r[43];
         }
         s->frag_count++;
         break;
      }
      case MALI_CS_OPCODE_FINISH_FRAGMENT: {
         pan_cast_and_unpack(ins, CS_FINISH_FRAGMENT, I);
         if (s->finish_count < MAX_EVENTS) {
            s->finish_inc[s->finish_count] = I.increment_fragment_completed;
            s->finish_first_chunk[s->finish_count] =
               sim_reg64(s, I.first_heap_chunk);
            s->finish_last_chunk[s->finish_count] =
               sim_reg64(s, I.last_heap_chunk);
         }
         s->finish_count++;
         break;
      }
      case MALI_CS_OPCODE_HEAP_OPERATION:
         s->heap_op_count++;
         break;
      default:
         CHECK(false, "interpreter: unexpected opcode %u at instruction %u",
               (unsigned)base.opcode, pc);
         s->bad = true;
         break;
      }

      pc = next;
   }
}

/* staging 寄存器与存活寄存器的记号：互不相同，也不像地址。 */
static uint32_t
reg_marker(unsigned reg)
{
   return 0x5a000000u | (reg << 8) | reg;
}

struct cs_env {
   struct cs_builder b;
   uint64_t instrs[MAX_INSTRS];
};

static void
env_init(struct cs_env *env)
{
   const struct cs_builder_conf conf = {
      .nr_registers = NR_REGS,
      .nr_kernel_registers = NR_KERNEL_REGS,
      .ls_sb_slot = 0,
   };
   const struct cs_buffer buffer = {
      .cpu = env->instrs,
      .gpu = 0x100000,
      .capacity = MAX_INSTRS,
   };

   memset(env->instrs, 0, sizeof(env->instrs));
   cs_builder_init(&env->b, &conf, buffer);
}

/* 循环之前的寄存器：staging 寄存器逐个填记号，再填位置着色器的程序描述符地址与
 * 第一个 tiler 描述符的地址；存活寄存器填记号。expect 收下这些值。 */
static void
emit_draw_state(struct cs_builder *b, uint64_t pos_spd, uint32_t *expect)
{
   for (unsigned i = 0; i < NR_REGS; i++)
      expect[i] = 0;

   for (unsigned i = 0; i < IDVS_SR_COUNT; i++) {
      cs_move32_to(b, cs_reg32(b, i), reg_marker(i));
      expect[i] = reg_marker(i);
   }

   cs_move64_to(b, cs_sr_reg64(b, IDVS, VERTEX_POS_SPD), pos_spd);
   expect[POS_SPD_LO] = (uint32_t)pos_spd;
   expect[POS_SPD_HI] = (uint32_t)(pos_spd >> 32);

   cs_move64_to(b, cs_sr_reg64(b, IDVS, TILER_CTX), TILER_DESC_BASE);
   expect[TILER_LO] = (uint32_t)TILER_DESC_BASE;
   expect[TILER_HI] = (uint32_t)(TILER_DESC_BASE >> 32);

   for (unsigned i = 0; i < ARRAY_SIZE(live_regs); i++) {
      cs_move32_to(b, cs_reg32(b, live_regs[i]), reg_marker(live_regs[i]));
      expect[live_regs[i]] = reg_marker(live_regs[i]);
   }
}

static bool
env_finish(struct cs_env *env, struct sim *s, const uint32_t *start_regs)
{
   cs_end(&env->b);

   bool ok = cs_is_valid(&env->b);
   CHECK(ok, "cs_builder ran out of space or failed");

   struct sim_mem_region regions[sizeof(s->mem_regions) / sizeof(s->mem_regions[0])];
   unsigned region_count = s->mem_region_count;
   memcpy(regions, s->mem_regions, sizeof(regions));

   memset(s, 0, sizeof(*s));
   memcpy(s->r, start_regs, sizeof(s->r));
   memcpy(s->mem_regions, regions, sizeof(regions));
   s->mem_region_count = region_count;
   if (ok)
      sim_run(s, env->instrs, env->b.root_chunk.size);

   cs_builder_fini(&env->b);
   return ok && !s->bad;
}


/* OOM 异常处理程序单测：
 *   - RUN_FRAGMENT 条数等于层数，第 i 条的 FBD_POINTER 等于表的第 i 项，包围框匹配；
 *   - FINISH_FRAGMENT 条数等于描述符个数，第 i 条读的是第 i 个描述符第 40 字节起的值；
 *   - 每个描述符第 0、40、48 字节被清零；
 *   - 跨循环存活的 r64～r67 与 r76～r77 不变。 */
static void
check_oom_handler(unsigned layer_count)
{
   unsigned td_count = pan_layer_td_count(layer_count);
   uint64_t table_gpu = 0x200000;
   uint64_t desc_gpu = 0x300000;
   uint64_t table[256];
   uint8_t desc_mem[32 * pan_size(TILER_CONTEXT)];
   uint64_t exp_top[32];
   uint64_t exp_bottom[32];

   assert(layer_count <= sizeof(table) / sizeof(table[0]));
   assert(td_count <= sizeof(exp_top) / sizeof(exp_top[0]));

   for (unsigned l = 0; l < layer_count; l++)
      table[l] = pan_ir_fbd_layer(0x408a1c40ull | 0x25, l, 64);

   memset(desc_mem, 0, sizeof(desc_mem));
   for (unsigned i = 0; i < td_count; i++) {
      uint8_t *desc = desc_mem + i * pan_size(TILER_CONTEXT);
      uint64_t poly_list = 0x11110000ull | (i + 1);
      uint64_t top = 0x22220000ull | ((i + 1) * 2);
      uint64_t bottom = 0x33330000ull | ((i + 1) * 2 + 1);
      memcpy(desc + 0, &poly_list, sizeof(poly_list));
      memcpy(desc + 40, &top, sizeof(top));
      memcpy(desc + 48, &bottom, sizeof(bottom));
      exp_top[i] = top;
      exp_bottom[i] = bottom;
   }

   struct cs_env env;
   struct sim s;
   memset(&s, 0, sizeof(s));
   sim_add_region(&s, table_gpu, table, layer_count * sizeof(uint64_t));
   sim_add_region(&s, desc_gpu, desc_mem, td_count * pan_size(TILER_CONTEXT));

   uint32_t start_regs[NR_REGS];
   for (unsigned i = 0; i < NR_REGS; i++)
      start_regs[i] = reg_marker(i);
   uint64_t oom_ctx_marker = 0x767676760000ull;
   start_regs[76] = (uint32_t)oom_ctx_marker;
   start_regs[77] = (uint32_t)(oom_ctx_marker >> 32);

   env_init(&env);

   uint32_t bbox_min = 0x00010002;
   uint32_t bbox_max = 0x003f003f;
   cs_move32_to(&env.b, cs_sr_reg32(&env.b, FRAGMENT, BBOX_MIN), bbox_min);
   cs_move32_to(&env.b, cs_sr_reg32(&env.b, FRAGMENT, BBOX_MAX), bbox_max);
   cs_move64_to(&env.b, cs_sr_reg64(&env.b, FRAGMENT, TEM_POINTER), 0);
   cs_move32_to(&env.b, cs_sr_reg32(&env.b, FRAGMENT, TEM_ROW_STRIDE), 0);

   struct cs_index layer_counter = cs_reg32(&env.b, 56);
   struct cs_index fbd_table = cs_reg64(&env.b, 58);
   cs_move32_to(&env.b, layer_counter, layer_count);
   cs_move64_to(&env.b, fbd_table, table_gpu);
   pan_csf_oom_run_fragment_per_layer(&env.b, layer_counter, fbd_table);

   struct cs_index td_counter = cs_reg32(&env.b, 56);
   struct cs_index desc = cs_reg64(&env.b, 50);
   struct cs_index completed_chunks = cs_reg_tuple(&env.b, 52, 4);
   struct cs_index zero = cs_reg64(&env.b, 48);

   cs_move32_to(&env.b, td_counter, td_count);
   cs_move64_to(&env.b, desc, desc_gpu);
   cs_move64_to(&env.b, zero, 0);
   pan_csf_oom_finish_fragment_per_td(&env.b, td_counter, desc,
                                      completed_chunks, zero);

   if (!env_finish(&env, &s, start_regs))
      return;

   CHECK(s.frag_count == layer_count,
         "%u layers: %u RUN_FRAGMENT, want %u",
         layer_count, s.frag_count, layer_count);
   for (unsigned l = 0; l < s.frag_count && l < MAX_EVENTS; l++) {
      CHECK(s.frag_fbd[l] == table[l],
            "%u layers: RUN_FRAGMENT #%u FBD_POINTER=0x%llx, want 0x%llx",
            layer_count, l, (unsigned long long)s.frag_fbd[l],
            (unsigned long long)table[l]);
      CHECK(s.frag_bbox_min[l] == bbox_min,
            "%u layers: RUN_FRAGMENT #%u bbox_min=0x%08x, want 0x%08x",
            layer_count, l, s.frag_bbox_min[l], bbox_min);
      CHECK(s.frag_bbox_max[l] == bbox_max,
            "%u layers: RUN_FRAGMENT #%u bbox_max=0x%08x, want 0x%08x",
            layer_count, l, s.frag_bbox_max[l], bbox_max);
   }

   CHECK(s.finish_count == td_count,
         "%u layers: %u FINISH_FRAGMENT, want %u",
         layer_count, s.finish_count, td_count);
   for (unsigned i = 0; i < s.finish_count && i < MAX_EVENTS; i++) {
      CHECK(s.finish_first_chunk[i] == exp_top[i],
            "%u layers: FINISH_FRAGMENT #%u top=0x%llx, want 0x%llx",
            layer_count, i, (unsigned long long)s.finish_first_chunk[i],
            (unsigned long long)exp_top[i]);
      CHECK(s.finish_last_chunk[i] == exp_bottom[i],
            "%u layers: FINISH_FRAGMENT #%u bottom=0x%llx, want 0x%llx",
            layer_count, i, (unsigned long long)s.finish_last_chunk[i],
            (unsigned long long)exp_bottom[i]);
      CHECK(s.finish_inc[i] == false,
            "%u layers: FINISH_FRAGMENT #%u increment_fragment_completed=%d, want false",
            layer_count, i, s.finish_inc[i]);
   }

   for (unsigned i = 0; i < td_count; i++) {
      uint8_t *d = desc_mem + i * pan_size(TILER_CONTEXT);
      uint64_t poly, top, bottom;
      memcpy(&poly, d + 0, sizeof(poly));
      memcpy(&top, d + 40, sizeof(top));
      memcpy(&bottom, d + 48, sizeof(bottom));
      CHECK(poly == 0, "%u layers: td #%u poly_list=0x%llx, want 0",
            layer_count, i, (unsigned long long)poly);
      CHECK(top == 0, "%u layers: td #%u completed_top=0x%llx, want 0",
            layer_count, i, (unsigned long long)top);
      CHECK(bottom == 0, "%u layers: td #%u completed_bottom=0x%llx, want 0",
            layer_count, i, (unsigned long long)bottom);
   }

   uint64_t r76 = sim_reg64(&s, 76);
   CHECK(r76 == oom_ctx_marker,
         "%u layers: r76-r77=0x%llx, want 0x%llx",
         layer_count, (unsigned long long)r76,
         (unsigned long long)oom_ctx_marker);

   for (unsigned i = 0; i < sizeof(live_regs) / sizeof(live_regs[0]); i++) {
      unsigned reg = live_regs[i];
      CHECK(s.r[reg] == start_regs[reg],
            "%u layers: live r%u=0x%08x after OOM handler, want 0x%08x",
            layer_count, reg, s.r[reg], start_regs[reg]);
   }
}

static void
check_draw(unsigned layer_count, uint64_t pos_spd)
{
   unsigned td_count = pan_layer_td_count(layer_count);
   uint32_t zero[NR_REGS] = {0};
   uint32_t expect[NR_REGS];
   struct cs_env env;
   struct sim s;

   env_init(&env);
   emit_draw_state(&env.b, pos_spd, expect);
   pan_csf_run_idvs_per_td(&env.b, td_count, 0, cs_undef());

   if (!env_finish(&env, &s, zero))
      return;

   CHECK(s.idvs_count == td_count,
         "%u layers: %u RUN_IDVS, want %u (one per tiler descriptor)",
         layer_count, s.idvs_count, td_count);

   for (unsigned i = 0; i < s.idvs_count && i < MAX_EVENTS; i++) {
      const uint32_t *sr = s.idvs_sr[i];
      uint64_t tiler = sr[TILER_LO] | ((uint64_t)sr[TILER_HI] << 32);
      uint64_t spd = sr[POS_SPD_LO] | ((uint64_t)sr[POS_SPD_HI] << 32);

      CHECK(tiler == TILER_DESC_BASE + i * pan_size(TILER_CONTEXT),
            "%u layers: RUN_IDVS #%u TILER_CTX=0x%llx, want 0x%llx",
            layer_count, i, (unsigned long long)tiler,
            (unsigned long long)(TILER_DESC_BASE +
                                 i * pan_size(TILER_CONTEXT)));
      CHECK(spd == pos_spd,
            "%u layers: RUN_IDVS #%u position shader descriptor 0x%llx, "
            "want 0x%llx",
            layer_count, i, (unsigned long long)spd,
            (unsigned long long)pos_spd);

      for (unsigned reg = 0; reg < IDVS_SR_COUNT; reg++) {
         if (reg == TILER_LO || reg == TILER_HI)
            continue;
         CHECK(sr[reg] == expect[reg],
               "%u layers: RUN_IDVS #%u staging r%u=0x%08x, want 0x%08x",
               layer_count, i, reg, sr[reg], expect[reg]);
      }
   }

   CHECK(sim_reg64(&s, TILER_LO) == TILER_DESC_BASE,
         "%u layers: TILER_CTX after the loop 0x%llx, want 0x%llx",
         layer_count, (unsigned long long)sim_reg64(&s, TILER_LO),
         (unsigned long long)TILER_DESC_BASE);

   for (unsigned i = 0; i < ARRAY_SIZE(live_regs); i++) {
      unsigned reg = live_regs[i];
      CHECK(s.r[reg] == expect[reg],
            "%u layers: live r%u=0x%08x after the loop, want 0x%08x",
            layer_count, reg, s.r[reg], expect[reg]);
   }
}

static void
check_fragment(unsigned layer_count)
{
   unsigned td_count = pan_layer_td_count(layer_count);
   uint32_t zero[NR_REGS] = {0};
   uint32_t expect[NR_REGS];
   struct cs_env env;
   struct sim s;

   env_init(&env);
   emit_draw_state(&env.b, 0x29140, expect);
   pan_csf_finish_fragment_per_td(&env.b, td_count, TILER_DESC_BASE);

   if (!env_finish(&env, &s, zero))
      return;

   CHECK(s.load_count == td_count, "%u layers: %u LOAD_MULTIPLE, want %u",
         layer_count, s.load_count, td_count);
   for (unsigned i = 0; i < s.load_count && i < MAX_EVENTS; i++) {
      uint64_t want = TILER_DESC_BASE + i * pan_size(TILER_CONTEXT) + 40;
      CHECK(s.load_addr[i] == want,
            "%u layers: load #%u from 0x%llx, want 0x%llx", layer_count, i,
            (unsigned long long)s.load_addr[i], (unsigned long long)want);
   }

   CHECK(s.finish_count == td_count, "%u layers: %u FINISH_FRAGMENT, want %u",
         layer_count, s.finish_count, td_count);
   for (unsigned i = 0; i < s.finish_count && i < MAX_EVENTS; i++) {
      CHECK(s.finish_inc[i] == (td_count == 1),
            "%u layers: FINISH_FRAGMENT #%u increment_fragment_completed=%d, "
            "want %d",
            layer_count, i, s.finish_inc[i], td_count == 1);
   }
   CHECK(s.heap_op_count == (td_count > 1 ? 1u : 0u),
         "%u layers: %u HEAP_OPERATION, want %u", layer_count, s.heap_op_count,
         td_count > 1 ? 1u : 0u);

   /* 片元作业末尾不访问 staging 寄存器与存活寄存器。 */
   for (unsigned reg = 0; reg < NR_REGS; reg++) {
      if (reg >= IDVS_SR_COUNT && expect[reg] == 0)
         continue;
      CHECK(s.r[reg] == expect[reg],
            "%u layers: r%u=0x%08x after the fragment tail, want 0x%08x",
            layer_count, reg, s.r[reg], expect[reg]);
   }
}

/* 对照：同样的循环，计数放在 r17（位置着色器程序描述符地址的高半）。 */
static void
emit_loop_counter_r17(struct cs_builder *b, unsigned td_count)
{
   struct cs_index counter = cs_reg32(b, 17);
   struct cs_index tiler_ctx = cs_sr_reg64(b, IDVS, TILER_CTX);

   cs_move32_to(b, counter, td_count);
   cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
      pan_csf_emit_run_idvs(b, 0, cs_undef());
      cs_add32(b, counter, counter, -1);
      cs_add64(b, tiler_ctx, tiler_ctx, pan_size(TILER_CONTEXT));
   }
   cs_add64(b, tiler_ctx, tiler_ctx,
            -(int)(td_count * pan_size(TILER_CONTEXT)));
}

static void
test_counter_in_staging_reg(void)
{
   static const struct {
      uint64_t pos_spd;
      uint64_t fault_va;
   } board[] = {
      {0x29140, 0x200029140ull},  /* ARM64 */
      {0x1f3140, 0x2001f3140ull}, /* x64、x86 */
   };

   for (unsigned k = 0; k < ARRAY_SIZE(board); k++) {
      uint32_t zero[NR_REGS] = {0};
      uint32_t expect[NR_REGS];
      struct cs_env env;
      struct sim s;

      env_init(&env);
      emit_draw_state(&env.b, board[k].pos_spd, expect);
      emit_loop_counter_r17(&env.b, pan_layer_td_count(16));

      if (!env_finish(&env, &s, zero))
         continue;

      CHECK(s.idvs_count >= 1, "counter in r17: no RUN_IDVS");
      if (s.idvs_count < 1)
         continue;

      uint64_t spd = s.idvs_sr[0][POS_SPD_LO] |
                     ((uint64_t)s.idvs_sr[0][POS_SPD_HI] << 32);
      CHECK(spd == board[k].fault_va,
            "counter in r17: first RUN_IDVS reads the position shader "
            "descriptor at 0x%llx, want the board fault address 0x%llx",
            (unsigned long long)spd, (unsigned long long)board[k].fault_va);
   }
}

/* OOM 上下文里两张表的偏移，与 pan_csf.h 的 PACKED 布局一致：
 * fbd_table_first 在 76、fbd_table_middle 在 84。 */
#define OOM_FIRST_OFFSET  76
#define OOM_MIDDLE_OFFSET 84

/* 处理程序按调用次数选 FIRST / MIDDLE 表：计数 0 取 FIRST，非 0 取 MIDDLE。
 * 两张表用不同地址，避免选错后恰好相等。 */
static void
test_oom_select_table(void)
{
   static const struct {
      uint32_t counter;
      uint64_t want;
   } cases[] = {
      {0, 0x510000},
      {1, 0x520000},
      {151, 0x520000},
   };
   const uint64_t first = cases[0].want, middle = cases[1].want;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      uint8_t ctx_mem[100] = {0};
      uint32_t start_regs[NR_REGS] = {0};
      struct cs_env env;
      struct sim s;

      memcpy(ctx_mem + OOM_FIRST_OFFSET, &first, sizeof(first));
      memcpy(ctx_mem + OOM_MIDDLE_OFFSET, &middle, sizeof(middle));
      memset(&s, 0, sizeof(s));
      sim_add_region(&s, 0x600000, ctx_mem, sizeof(ctx_mem));
      start_regs[76] = 0x600000;
      start_regs[77] = 0;
      start_regs[47] = cases[i].counter;

      env_init(&env);
      pan_csf_oom_select_fbd_table(&env.b, cs_reg64(&env.b, 76),
                                   cs_reg32(&env.b, 47), cs_reg64(&env.b, 58),
                                   OOM_FIRST_OFFSET, OOM_MIDDLE_OFFSET);
      if (!env_finish(&env, &s, start_regs))
         continue;

      CHECK(sim_reg64(&s, 58) == cases[i].want,
            "counter %u: FBD table=0x%llx, want 0x%llx", cases[i].counter,
            (unsigned long long)sim_reg64(&s, 58),
            (unsigned long long)cases[i].want);
   }
}

/* 批尾片元作业按同一个计数选描述符：0 用普通描述符，非 0 用 LAST。 */
static void
test_fragment_select_fbd(void)
{
   static const struct {
      uint32_t counter;
      uint64_t want;
   } cases[] = {
      {0, 0x710000},
      {1, 0x720000},
   };
   const uint64_t normal = cases[0].want, last = cases[1].want;

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      uint8_t ctx_mem[100] = {0};
      uint32_t start_regs[NR_REGS] = {0};
      struct cs_env env;
      struct sim s;

      memcpy(ctx_mem, &cases[i].counter, sizeof(cases[i].counter));
      memset(&s, 0, sizeof(s));
      sim_add_region(&s, 0x800000, ctx_mem, sizeof(ctx_mem));
      start_regs[76] = 0x800000;
      start_regs[77] = 0;

      env_init(&env);
      pan_csf_select_fragment_fbd(&env.b, normal, cs_reg64(&env.b, 76),
                                  cs_reg32(&env.b, 78), last);
      cs_run_fragment(&env.b, false, MALI_TILE_RENDER_ORDER_Z_ORDER);
      if (!env_finish(&env, &s, start_regs))
         continue;

      CHECK(s.frag_count == 1, "counter %u: %u RUN_FRAGMENT, want 1",
            cases[i].counter, s.frag_count);
      if (s.frag_count != 1)
         continue;
      CHECK(s.frag_fbd[0] == cases[i].want,
            "counter %u: RUN_FRAGMENT FBD_POINTER=0x%llx, want 0x%llx",
            cases[i].counter, (unsigned long long)s.frag_fbd[0],
            (unsigned long long)cases[i].want);
   }
}

static void
test_tiler_descriptor_count(void)
{
   CHECK(pan_layer_td_count(1) == 1, "1 layer: td_count=%u",
         pan_layer_td_count(1));
   CHECK(pan_layer_td_count(8) == 1, "8 layers: td_count=%u",
         pan_layer_td_count(8));
   CHECK(pan_layer_td_count(9) == 2, "9 layers: td_count=%u",
         pan_layer_td_count(9));
   CHECK(pan_layer_td_count(16) == 2, "16 layers: td_count=%u",
         pan_layer_td_count(16));
   CHECK(pan_layer_td_count(256) == 32, "256 layers: td_count=%u",
         pan_layer_td_count(256));
}

/* 清除入口的层分段（pan_clear_layers.h）。能分层绘制时一段最多 256 层，不能时逐层
 * 清：u_blitter 不能分层绘制时一次只清第一层。层数取 6（立方与 RK_GS=0 下 10.x 的
 * 6 层数组清除，开发板判据的用例）、16 与 300（超过一个批的层数上限），另有视图
 * 没绑层范围（last 小于 first）的占位。 */
static void
test_clear_chunks(void)
{
   static const struct {
      unsigned first, last;
      bool layered;
      unsigned chunks;
   } cases[] = {
      {0, 5, true, 1},     {0, 5, false, 6},   {2, 17, false, 16},
      {0, 299, true, 2},   {0, 299, false, 300}, {3, 3, false, 1},
      {4, 0, false, 1},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const unsigned first = cases[i].first, last = cases[i].last;
      const bool layered = cases[i].layered;
      const unsigned n = pan_clear_chunk_count(first, last, layered);
      unsigned covered = 0;

      CHECK(n == cases[i].chunks, "case %u: %u chunks, want %u", i, n,
            cases[i].chunks);

      for (unsigned c = 0; c < n; c++) {
         const struct pan_layer_range r =
            pan_clear_chunk(first, last, c, layered);

         if (n == 1) {
            CHECK(r.first_layer == first && r.last_layer == last,
                  "case %u: a single chunk must keep [%u, %u]", i, first, last);
            continue;
         }
         CHECK(r.first_layer == first + covered,
               "case %u chunk %u: starts at %u, want %u", i, c, r.first_layer,
               first + covered);
         CHECK(pan_layer_range_count(r.first_layer, r.last_layer) <=
                  pan_clear_layers_per_chunk(layered),
               "case %u chunk %u: too many layers", i, c);
         if (!layered)
            CHECK(r.first_layer == r.last_layer,
                  "case %u chunk %u: [%u, %u] is not one layer", i, c,
                  r.first_layer, r.last_layer);
         covered += pan_layer_range_count(r.first_layer, r.last_layer);
      }

      if (n > 1)
         CHECK(first + covered == last + 1, "case %u: covers %u layers", i,
               covered);
   }

   /* 能分层绘制时与分层绘制的分段（pan_viewport_array.h 的 pan_layer_chunk）逐段相同 */
   for (unsigned c = 0; c < 2; c++) {
      const struct pan_layer_range a = pan_clear_chunk(0, 299, c, true);
      const struct pan_layer_range b = pan_layer_chunk(0, 299, c);

      CHECK(a.first_layer == b.first_layer && a.last_layer == b.last_layer,
            "layered chunk %u differs from pan_layer_chunk", c);
   }
}

int
main(void)
{
   test_clear_chunks();

   static const unsigned layers[] = {1, 8, 9, 16, 256};
   static const uint64_t board_spd[] = {0x29140, 0x1f3140};

   CHECK(PAN_CSF_LAYER_LOOP_REG >= IDVS_SR_COUNT,
         "loop counter r%u is an IDVS staging register",
         PAN_CSF_LAYER_LOOP_REG);
   for (unsigned i = 0; i < ARRAY_SIZE(live_regs); i++) {
      CHECK(PAN_CSF_LAYER_LOOP_REG != live_regs[i],
            "loop counter r%u is a live register", PAN_CSF_LAYER_LOOP_REG);
   }

   test_tiler_descriptor_count();
   test_counter_in_staging_reg();
   test_oom_select_table();
   test_fragment_select_fbd();

   for (unsigned i = 0; i < ARRAY_SIZE(layers); i++) {
      for (unsigned k = 0; k < ARRAY_SIZE(board_spd); k++)
         check_draw(layers[i], board_spd[k]);
      check_fragment(layers[i]);
      check_oom_handler(layers[i]);
   }

   if (failures) {
      printf("pan_csf_layers: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_csf_layers: all passed\n");
   return 0;
}
