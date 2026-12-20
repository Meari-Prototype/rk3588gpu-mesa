/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 条件渲染跳过包装的单测（csf/panvk_cond_render.h）。
 *
 * 自己建一个 96 个寄存器的命令流构造器，用与驱动相同的一对暂存寄存器
 * （82 号 = 暂存 16 号存谓词值、80 号 = 暂存 14 号存地址）与子队列上下文
 * （90 号对）调开始与结束函数，再逐条解包核对：
 *   1. 条件关闭：输出与不包装时逐字相同、条数相同；
 *   2. 打开、不反转：载入地址、载入 32 位值、WAIT、BRANCH 条件 EQUAL（执行条件
 *      NEQUAL 取反），偏移跳过被包住的整段；
 *   3. 打开、反转（执行条件 EQUAL）：BRANCH 条件 NEQUAL；
 *   4. 继承：从子队列上下文寄存器加标志偏移载入，BRANCH 条件 EQUAL；
 *   5. 包住一个 cs_while：BRANCH 跳过整个循环（含循环的回跳分支）；
 *   6. 抑制（光追派发）：条件开着且为假、再叠一条计数守卫时，suppressed 为真的
 *      状态一条指令也不多录，与不包装时逐字相同；去掉 suppressed 后又多录四条。
 *
 * 期望的偏移按 cs_builder.h 的定义由被包住的指令条数得出（目标位置减分支的下
 * 一条位置），不手算指令编码。
 */
// 文档：VK-CMD-COND

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "genxml/cs_builder.h"
#include "csf/panvk_cond_render.h"

/* The pure predicates and the guarded program-counter emitter live at the
 * top of csf/panvk_vX_cmd_draw.c: with this macro only that small section is
 * compiled, so the tests below exercise the production helpers directly. */
#define PANVK_LAYER_PLAN_UNIT_TEST
#include "csf/panvk_vX_cmd_draw.c"
#undef PANVK_LAYER_PLAN_UNIT_TEST

/* 暂存寄存器的物理号：暂存 16 号 = 66 + 16、暂存 14 号 = 66 + 14。 */
#define PRED_VAL_REG          82u
#define PRED_ADDR_REG         80u
#define INHERIT_REG           90u
#define INHERIT_FLAG_OFFSET   0x40u

#define PREDICATE_ADDR 0x123456789abcul
#define GUARD_COUNT_ADDR 0x987654321cdef0ul
#define BODY_IMMEDIATE 0xdeadbeefu

#define MAX_OUTPUT_SIZE 512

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

static void
emit_body(struct cs_builder *b, bool use_while)
{
   if (use_while) {
      struct cs_index counter = cs_reg32(b, 42);

      cs_move32_to(b, counter, 3);
      cs_while(b, MALI_CS_CONDITION_GREATER, counter) {
         cs_add32(b, counter, counter, -1);
      }
      return;
   }

   cs_move32_to(b, cs_reg32(b, 42), BODY_IMMEDIATE);
}

/* 建一条命令流，wrap 为真时用 cond 包的 begin/end 包住一段固定或带循环的作业。
 * 返回条数；构造器拒绝时返回 0。 */
static unsigned
build_stream(uint64_t *out, const struct panvk_cond_render_state *cond,
             bool wrap, bool use_while)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);

   if (wrap) {
      panvk_cond_render_wrap(&b, cond, cs_reg32(&b, PRED_VAL_REG),
                             cs_reg64(&b, PRED_ADDR_REG),
                             cs_reg64(&b, INHERIT_REG),
                             INHERIT_FLAG_OFFSET) {
         emit_body(&b, use_while);
      }
   } else {
      emit_body(&b, use_while);
   }

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 条件关闭：与不包装时的输出逐字相同、条数相同。 */
static void
test_disabled(void)
{
   static uint64_t plain[MAX_OUTPUT_SIZE];
   static uint64_t wrapped[MAX_OUTPUT_SIZE];
   const struct panvk_cond_render_state cond = {0};

   const unsigned plain_count = build_stream(plain, &cond, false, false);
   const unsigned wrapped_count = build_stream(wrapped, &cond, true, false);

   CHECK(plain_count != 0 && plain_count == wrapped_count,
         "disabled: plain %u instruction(s), wrapped %u, want the same count",
         plain_count, wrapped_count);
   CHECK(memcmp(plain, wrapped, plain_count * sizeof(plain[0])) == 0,
         "disabled: the wrapped stream differs from the plain stream");
}

/* 开、按执行条件下的分支。返回 BRANCH 的下标，供调用方核偏移。 */
static unsigned
check_enabled_stream(const struct panvk_cond_render_state *cond,
                     enum mali_cs_condition want_branch_cond,
                     bool use_while, bool inherited, const char *name)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   const unsigned count = build_stream(instrs, cond, true, use_while);
   /* 循环体 = 初始条件分支、MOVE32、ADD_IMM32、回跳分支。 */
   const unsigned body = use_while ? 4 : 1;
   unsigned branch_idx = inherited ? 2 : 3;

   CHECK(count == branch_idx + 1 + body,
         "%s: %u instruction(s), want %u before the body plus %u in it", name,
         count, branch_idx + 1, body);
   if (count != branch_idx + 1 + body)
      return branch_idx;

   if (inherited) {
      pan_cast_and_unpack(&instrs[0], CS_LOAD_MULTIPLE, load);

      CHECK(load.opcode == MALI_CS_OPCODE_LOAD_MULTIPLE,
            "%s: instr 0 is opcode %u, want LOAD_MULTIPLE", name,
            (unsigned)load.opcode);
      CHECK(load.base_register == PRED_VAL_REG,
            "%s: load destination is r%u, want r%u", name,
            (unsigned)load.base_register, PRED_VAL_REG);
      CHECK(load.mask == BITFIELD_MASK(1),
            "%s: load mask is 0x%x, want one word", name, (unsigned)load.mask);
      CHECK(load.address == INHERIT_REG,
            "%s: load address register is r%u, want r%u", name,
            (unsigned)load.address, INHERIT_REG);
      CHECK(load.offset == INHERIT_FLAG_OFFSET,
            "%s: load offset is %d, want %u", name, (int)load.offset,
            INHERIT_FLAG_OFFSET);
   } else {
      pan_cast_and_unpack(&instrs[0], CS_MOVE48, move);

      CHECK(move.opcode == MALI_CS_OPCODE_MOVE48,
            "%s: instr 0 is opcode %u, want MOVE48", name,
            (unsigned)move.opcode);
      CHECK(move.destination == PRED_ADDR_REG,
            "%s: the address goes to r%u, want r%u", name,
            (unsigned)move.destination, PRED_ADDR_REG);
      CHECK(move.immediate == PREDICATE_ADDR,
            "%s: address is 0x%" PRIx64 ", want 0x%" PRIx64, name,
            move.immediate, (uint64_t)PREDICATE_ADDR);

      pan_cast_and_unpack(&instrs[1], CS_LOAD_MULTIPLE, load);

      CHECK(load.opcode == MALI_CS_OPCODE_LOAD_MULTIPLE,
            "%s: instr 1 is opcode %u, want LOAD_MULTIPLE", name,
            (unsigned)load.opcode);
      CHECK(load.base_register == PRED_VAL_REG,
            "%s: load destination is r%u, want r%u", name,
            (unsigned)load.base_register, PRED_VAL_REG);
      CHECK(load.mask == BITFIELD_MASK(1),
            "%s: load mask is 0x%x, want one word", name, (unsigned)load.mask);
      CHECK(load.address == PRED_ADDR_REG,
            "%s: load address register is r%u, want r%u", name,
            (unsigned)load.address, PRED_ADDR_REG);
      CHECK(load.offset == 0, "%s: load offset is %d, want 0", name,
            (int)load.offset);
   }

   /* 载入与分支之间排一条 WAIT：分支读的值刚由 LOAD 写入。 */
   pan_cast_and_unpack(&instrs[branch_idx - 1], CS_WAIT, wait);

   CHECK(wait.opcode == MALI_CS_OPCODE_WAIT,
         "%s: instr %u is opcode %u, want WAIT", name, branch_idx - 1,
         (unsigned)wait.opcode);
   CHECK(wait.wait_mask & BITFIELD_BIT(0),
         "%s: WAIT mask is 0x%x, want the load/store scoreboard slot", name,
         (unsigned)wait.wait_mask);

   pan_cast_and_unpack(&instrs[branch_idx], CS_BRANCH, branch);

   CHECK(branch.opcode == MALI_CS_OPCODE_BRANCH,
         "%s: instr %u is opcode %u, want BRANCH", name, branch_idx,
         (unsigned)branch.opcode);
   CHECK(branch.condition == want_branch_cond,
         "%s: branch condition is %u, want %u", name,
         (unsigned)branch.condition, (unsigned)want_branch_cond);
   CHECK(branch.value == PRED_VAL_REG,
         "%s: branch reads r%u, want r%u", name, (unsigned)branch.value,
         PRED_VAL_REG);
   CHECK(branch.offset == body,
         "%s: branch offset is %d, want %u (the whole wrapped body)", name,
         (int)branch.offset, body);

   if (use_while) {
      pan_cast_and_unpack(&instrs[count - 1], CS_BRANCH, loop_branch);

      CHECK(loop_branch.opcode == MALI_CS_OPCODE_BRANCH,
            "%s: the last instruction is opcode %u, want the loop back edge",
            name, (unsigned)loop_branch.opcode);
   } else {
      pan_cast_and_unpack(&instrs[count - 1], CS_MOVE32, move);

      CHECK(move.opcode == MALI_CS_OPCODE_MOVE32,
            "%s: the last instruction is opcode %u, want MOVE32", name,
            (unsigned)move.opcode);
      CHECK(move.destination == 42,
            "%s: the body writes r%u, want r42", name,
            (unsigned)move.destination);
      CHECK(move.immediate == BODY_IMMEDIATE,
            "%s: the body writes 0x%" PRIx64 ", want 0x%x", name,
            move.immediate, BODY_IMMEDIATE);
   }

   return branch_idx;
}

/* 开、不反转（执行条件 NEQUAL）：BRANCH 条件取反为 EQUAL。 */
static void
test_enabled_nequal(void)
{
   const struct panvk_cond_render_state cond = {
      .enabled = true,
      .addr = PREDICATE_ADDR,
      .exec_cond = MALI_CS_CONDITION_NEQUAL,
   };

   check_enabled_stream(&cond, MALI_CS_CONDITION_EQUAL, false, false,
                        "enabled non-inverted");
}

/* 开、反转（执行条件 EQUAL）：BRANCH 条件取反为 NEQUAL。 */
static void
test_enabled_equal(void)
{
   const struct panvk_cond_render_state cond = {
      .enabled = true,
      .addr = PREDICATE_ADDR,
      .exec_cond = MALI_CS_CONDITION_EQUAL,
   };

   check_enabled_stream(&cond, MALI_CS_CONDITION_NEQUAL, false, false,
                        "enabled inverted");
}

/* 继承：从子队列上下文的标志载入，非零即执行；开始函数内部把执行条件取反，
 * BRANCH 的条件是 EQUAL。 */
static void
test_inherited(void)
{
   const struct panvk_cond_render_state cond = {
      .enabled = false,
      .inherited = true,
      .addr = PREDICATE_ADDR,
      .exec_cond = MALI_CS_CONDITION_EQUAL,
   };

   check_enabled_stream(&cond, MALI_CS_CONDITION_EQUAL, false, true,
                        "inherited");
}

/* 包住一个 cs_while：分支跳过整个循环，含回跳。 */
static void
test_while_loop(void)
{
   const struct panvk_cond_render_state cond = {
      .enabled = true,
      .addr = PREDICATE_ADDR,
      .exec_cond = MALI_CS_CONDITION_NEQUAL,
   };

   check_enabled_stream(&cond, MALI_CS_CONDITION_EQUAL, true, false,
                        "while loop");
}

/* 抑制：光追派发借道计算派发落地，不受条件渲染控制。条件开着（谓词缓冲里的值为零，
 * 执行条件 NEQUAL 时会跳过）再叠一条计数守卫，suppressed 为真的状态一条指令也不多
 * 录，作业照常发出；去掉 suppressed 之后同一个状态又多录四条，证明抑制位是让它
 * 不套的原因。 */
static void
test_suppressed(void)
{
   static uint64_t plain[MAX_OUTPUT_SIZE];
   static uint64_t wrapped[MAX_OUTPUT_SIZE];
   const struct panvk_cond_render_state cond = {
      .enabled = true,
      .addr = PREDICATE_ADDR,
      .exec_cond = MALI_CS_CONDITION_NEQUAL,
      .suppressed = true,
      .guard = {
         .count = true,
         .count_addr = GUARD_COUNT_ADDR,
         .index = 0,
      },
   };

   const unsigned plain_count = build_stream(plain, &cond, false, false);
   const unsigned wrapped_count = build_stream(wrapped, &cond, true, false);

   CHECK(plain_count != 0 && plain_count == wrapped_count,
         "suppressed: plain %u instruction(s), wrapped %u, want the same count",
         plain_count, wrapped_count);
   CHECK(memcmp(plain, wrapped, plain_count * sizeof(plain[0])) == 0,
         "suppressed: the wrapped stream differs from the plain stream");

   struct panvk_cond_render_state live = cond;
   live.suppressed = false;
   live.guard.count = false;

   const unsigned live_count = build_stream(wrapped, &live, true, false);

   CHECK(live_count == plain_count + 4,
         "not suppressed: %u instruction(s), want %u (the plain stream plus the "
         "address, the load, the wait and the branch)",
         live_count, plain_count + 4);
}

#define PRIMS_ADDR_REG 66u
#define PRIMS_VAL_REG  68u
#define PRIMS_BODY_COUNT 6u

static unsigned
build_prims_generated_stream(uint64_t *out,
                             const struct panvk_cond_render_state *cond,
                             uint32_t prims_generated)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);
   panvk_emit_prims_generated_direct_add(
      &b, cond, cs_reg64(&b, INHERIT_REG), INHERIT_FLAG_OFFSET, PREDICATE_ADDR,
      prims_generated);

   const bool valid = cs_is_valid(&b);
   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;
   cs_builder_fini(&b);
   return count;
}

static void
check_prims_generated_body(const uint64_t *instrs, unsigned count,
                           uint32_t prims_generated)
{
   pan_cast_and_unpack(&instrs[0], CS_MOVE48, move);
   CHECK(move.opcode == MALI_CS_OPCODE_MOVE48 &&
            move.destination == PRIMS_ADDR_REG &&
            move.immediate == PREDICATE_ADDR,
         "prims query body: mov report address to r%u (0x%" PRIx64
         "), want scratch 0..1 r%u (0x%" PRIx64 ")",
         (unsigned)move.destination, move.immediate,
         (unsigned)PRIMS_ADDR_REG, PREDICATE_ADDR);

   pan_cast_and_unpack(&instrs[1], CS_LOAD_MULTIPLE, load);
   CHECK(load.opcode == MALI_CS_OPCODE_LOAD_MULTIPLE &&
            load.base_register == PRIMS_VAL_REG &&
            load.address == PRIMS_ADDR_REG && load.mask == 1 &&
            load.offset == 0,
         "prims query body: load (base r%u, address r%u, mask %u, offset %u)"
         " does not load the 32-bit report into scratch 2 (r%u)",
         (unsigned)load.base_register, (unsigned)load.address,
         (unsigned)load.mask, (unsigned)load.offset, (unsigned)PRIMS_VAL_REG);

   pan_cast_and_unpack(&instrs[2], CS_WAIT, load_wait);
   CHECK(load_wait.opcode == MALI_CS_OPCODE_WAIT &&
            load_wait.wait_mask != 0,
         "prims query body: instr 2 is opcode %u wait_mask 0x%x, want WAIT"
         " waiting for the load", (unsigned)load_wait.opcode,
         (unsigned)load_wait.wait_mask);

   pan_cast_and_unpack(&instrs[3], CS_ADD_IMM32, add);
   CHECK(add.opcode == MALI_CS_OPCODE_ADD_IMMEDIATE32 &&
            add.destination == PRIMS_VAL_REG &&
            add.source == PRIMS_VAL_REG &&
            add.immediate == (int64_t)prims_generated,
         "prims query body: add r%u = r%u + %" PRIi64 ", want r%u += %u",
         (unsigned)add.destination, (unsigned)add.source, add.immediate,
         (unsigned)PRIMS_VAL_REG, prims_generated);

   pan_cast_and_unpack(&instrs[4], CS_STORE_MULTIPLE, store);
   CHECK(store.opcode == MALI_CS_OPCODE_STORE_MULTIPLE &&
            store.base_register == PRIMS_VAL_REG &&
            store.address == PRIMS_ADDR_REG && store.mask == 1 &&
            store.offset == 0,
         "prims query body: store (base r%u, address r%u, mask %u, offset %u)"
         " does not store scratch 2 back to scratch 0..1",
         (unsigned)store.base_register, (unsigned)store.address,
         (unsigned)store.mask, (unsigned)store.offset);

   pan_cast_and_unpack(&instrs[5], CS_WAIT, store_wait);
   CHECK(store_wait.opcode == MALI_CS_OPCODE_WAIT &&
            store_wait.wait_mask != 0,
         "prims query body: instr 5 is opcode %u wait_mask 0x%x, want WAIT"
         " flushing the stores", (unsigned)store_wait.opcode,
         (unsigned)store_wait.wait_mask);
   CHECK(count == PRIMS_BODY_COUNT,
         "prims query body: %u instruction(s), want %u", count,
         PRIMS_BODY_COUNT);
}

/* The direct-draw primitives-generated add from update_prims_generated_query
 * must go through the production helper:
 *  1. with conditional rendering disabled the stream is the production
 *     move/load/add/store/flush body using scratch 0..1 for the report address
 *     and scratch 2 for the value;
 *  2. with it enabled the four-instruction preamble (move predicate address
 *     to scratch 14, load predicate value into scratch 16, wait, branch)
 *     guards that whole production body; the register pairs 0/2 and 14/16 do
 *     not overlap;
 *  3. inherited conditional rendering loads the flag from the subqueue
 *     context into scratch 16 and guards the same body. */
static void
test_prims_generated_direct(void)
{
   static uint64_t stream[MAX_OUTPUT_SIZE];
   const uint32_t prims_generated = 24;

   CHECK(PANVK_EMIT_PRIMS_SCRATCH_BASE == PRIMS_ADDR_REG &&
            PRED_VAL_REG == PRIMS_ADDR_REG + 16 &&
            PRED_ADDR_REG == PRIMS_ADDR_REG + 14 &&
            PRIMS_VAL_REG == PRIMS_ADDR_REG + 2,
         "prims query: scratch register layout changed: base %u, pred %u/%u,"
         " body %u/%u",
         (unsigned)PANVK_EMIT_PRIMS_SCRATCH_BASE, (unsigned)PRED_VAL_REG,
         (unsigned)PRED_ADDR_REG, (unsigned)PRIMS_ADDR_REG,
         (unsigned)PRIMS_VAL_REG);

   const struct panvk_cond_render_state off = {0};
   const unsigned off_count =
      build_prims_generated_stream(stream, &off, prims_generated);
   CHECK(off_count == PRIMS_BODY_COUNT,
         "prims query disabled: %u instruction(s), want %u", off_count,
         PRIMS_BODY_COUNT);
   if (off_count == PRIMS_BODY_COUNT)
      check_prims_generated_body(stream, off_count, prims_generated);

   const struct panvk_cond_render_state on = {
      .enabled = true,
      .addr = PREDICATE_ADDR,
      .exec_cond = MALI_CS_CONDITION_NEQUAL,
   };
   const unsigned on_count =
      build_prims_generated_stream(stream, &on, prims_generated);
   const unsigned preamble = 4; /* move addr, load, wait, branch */

   CHECK(on_count == PRIMS_BODY_COUNT + preamble,
         "prims query enabled: %u instruction(s), want %u + %u preamble",
         on_count, PRIMS_BODY_COUNT, preamble);
   if (on_count != PRIMS_BODY_COUNT + preamble)
      return;

   pan_cast_and_unpack(&stream[0], CS_MOVE48, pred_move);
   CHECK(pred_move.opcode == MALI_CS_OPCODE_MOVE48 &&
            pred_move.destination == PRED_ADDR_REG &&
            pred_move.immediate == PREDICATE_ADDR,
         "prims query enabled: preamble does not load the predicate address"
         " into scratch 14 (dest r%u, addr 0x%" PRIx64 ")",
         (unsigned)pred_move.destination, pred_move.immediate);

   pan_cast_and_unpack(&stream[1], CS_LOAD_MULTIPLE, pred_load);
   CHECK(pred_load.opcode == MALI_CS_OPCODE_LOAD_MULTIPLE &&
            pred_load.base_register == PRED_VAL_REG &&
            pred_load.address == PRED_ADDR_REG,
         "prims query enabled: preamble does not load the predicate into"
         " scratch 16 (base r%u, address r%u)",
         (unsigned)pred_load.base_register, (unsigned)pred_load.address);

   pan_cast_and_unpack(&stream[3], CS_BRANCH, branch);
   CHECK(branch.opcode == MALI_CS_OPCODE_BRANCH,
         "prims query enabled: instr 3 is opcode %u, want BRANCH",
         (unsigned)branch.opcode);
   CHECK(branch.condition == MALI_CS_CONDITION_EQUAL,
         "prims query enabled: branch condition %u, want EQUAL (skip when the"
         " NEQUAL predicate is false)", (unsigned)branch.condition);
   CHECK(branch.value == PRED_VAL_REG,
         "prims query enabled: branch reads r%u, want the predicate value r%u",
         (unsigned)branch.value, (unsigned)PRED_VAL_REG);
   CHECK(branch.offset == PRIMS_BODY_COUNT,
         "prims query enabled: branch skips %d, want %u (the whole add)",
         (int)branch.offset, PRIMS_BODY_COUNT);

   check_prims_generated_body(&stream[preamble], PRIMS_BODY_COUNT,
                              prims_generated);

   const struct panvk_cond_render_state inherited = {
      .inherited = true,
      .addr = PREDICATE_ADDR,
      .exec_cond = MALI_CS_CONDITION_NEQUAL,
   };
   const unsigned inherited_count =
      build_prims_generated_stream(stream, &inherited, prims_generated);
   const unsigned inherited_preamble = 3; /* load flag, wait, branch */

   CHECK(inherited_count == PRIMS_BODY_COUNT + inherited_preamble,
         "prims query inherited: %u instruction(s), want %u + %u preamble",
         inherited_count, PRIMS_BODY_COUNT, inherited_preamble);
   if (inherited_count == PRIMS_BODY_COUNT + inherited_preamble) {
      pan_cast_and_unpack(&stream[0], CS_LOAD_MULTIPLE, inherit_load);
      CHECK(inherit_load.opcode == MALI_CS_OPCODE_LOAD_MULTIPLE &&
               inherit_load.base_register == PRED_VAL_REG &&
               inherit_load.address == INHERIT_REG &&
               inherit_load.offset == INHERIT_FLAG_OFFSET,
            "prims query inherited: flag load (base r%u, addr r%u, off 0x%x)"
            " does not use scratch 16 from subqueue ctx",
            (unsigned)inherit_load.base_register,
            (unsigned)inherit_load.address, (unsigned)inherit_load.offset);
      check_prims_generated_body(&stream[inherited_preamble], PRIMS_BODY_COUNT,
                                 prims_generated);
   }
}

/* Fake dirty-state queries for expanding the production
 * PANVK_RENDER_TILER_FLAGS_DIRTY macro in the host test. */
struct test_tiler_dirty_state {
   uint32_t gfx_bits;
   uint32_t dyn_bits;
   bool fs_user;
};

#define VS 0u
#define GS 1u
#define MS 2u
#define RENDER_STATE 3u
#define IA_PRIMITIVE_RESTART_ENABLE 0u
#define IA_PRIMITIVE_TOPOLOGY 1u
#define RS_DEPTH_CLAMP_ENABLE 2u
#define RS_DEPTH_CLIP_ENABLE 3u

#define gfx_state_dirty(c, bit) (((c)->gfx_bits & (1u << (bit))) != 0)
#define dyn_gfx_state_dirty(c, bit) (((c)->dyn_bits & (1u << (bit))) != 0)
#define fs_user_dirty(c) ((c)->fs_user)

/* Layered-rendering policy. The hardware layer index is driven by the shader
 * Layer output only when the framebuffer is layered: one layer ignores
 * gl_Layer; secondary command buffers do not know the layer count at record
 * time; multiview selects layers by view_mask. A render-state change also has
 * to mark the tiler flags dirty because layer_count/view_mask are part of the
 * render state. No-attachment layered rendering keeps its layers. */
static void
test_layer_plan_policy(void)
{
   CHECK(panvk_render_layer_index_enabled(true, false, 0, 4),
         "layered FBO: hardware layer index must stay enabled");
   CHECK(panvk_render_layer_index_enabled(true, false, 0, 2),
         "two-layer FBO: hardware layer index must stay enabled");
   CHECK(!panvk_render_layer_index_enabled(true, false, 0, 1),
         "single-layer FBO: gl_Layer must be ignored, disable the layer index");
   CHECK(panvk_render_layer_index_enabled(true, true, 0, 0),
         "secondary command buffer: layer count is runtime, keep it enabled");
   CHECK(panvk_render_layer_index_enabled(true, false, 0x1, 1),
         "multiview: view_mask controls layers, keep the layer index enabled");
   CHECK(panvk_render_layer_index_enabled(true, false, 0x8201, 16),
         "sparse multiview: view_mask controls layers");
   CHECK(!panvk_render_layer_index_enabled(false, false, 0, 4),
         "shader without Layer output: layer index stays disabled");
   CHECK(!panvk_render_layer_index_enabled(false, true, 0, 0),
         "shader without Layer output: layer index stays disabled at runtime");
   CHECK(!panvk_render_layer_index_enabled(false, false, 0x3, 2),
         "shader without Layer output: multiview layer index stays disabled");

   /* A layered rendering pass that changes layer_count without changing the
    * shader/pipeline (for example zink switching a no-attachment framebuffer
    * from default layers 4 to 1) only sets RENDER_STATE dirty. The production
    * dirty test must therefore be true for RENDER_STATE alone. */
   struct test_tiler_dirty_state state = {0};

   CHECK(!PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: an all-clean state must not rewrite TILER_FLAGS");
   state.gfx_bits = 1u << RENDER_STATE;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a render state (layer_count/view_mask) change must"
         " rewrite TILER_FLAGS");
   state.gfx_bits = 1u << VS;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a VS change must rewrite TILER_FLAGS");
   state.gfx_bits = 1u << GS;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a GS change must rewrite TILER_FLAGS");
   state.gfx_bits = 1u << MS;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: an MS change must rewrite TILER_FLAGS");
   state.gfx_bits = 0;
   state.fs_user = true;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a fragment-shader user change must rewrite TILER_FLAGS");
   state.fs_user = false;
   state.dyn_bits = 1u << IA_PRIMITIVE_RESTART_ENABLE;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a primitive-restart change must rewrite TILER_FLAGS");
   state.dyn_bits = 1u << IA_PRIMITIVE_TOPOLOGY;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a topology change must rewrite TILER_FLAGS");
   state.dyn_bits = 1u << RS_DEPTH_CLAMP_ENABLE;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a depth-clamp change must rewrite TILER_FLAGS");
   state.dyn_bits = 1u << RS_DEPTH_CLIP_ENABLE;
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: a depth-clip change must rewrite TILER_FLAGS");
   state.dyn_bits = 0;
   CHECK(!PANVK_RENDER_TILER_FLAGS_DIRTY(&state, false),
         "tiler flags: clearing the dirty bits must clear the rewrite");
   CHECK(PANVK_RENDER_TILER_FLAGS_DIRTY(&state, true),
         "tiler flags: a per-view pass must rewrite TILER_FLAGS");
}

#undef VS
#undef GS
#undef MS
#undef RENDER_STATE
#undef IA_PRIMITIVE_RESTART_ENABLE
#undef IA_PRIMITIVE_TOPOLOGY
#undef RS_DEPTH_CLAMP_ENABLE
#undef RS_DEPTH_CLIP_ENABLE
#undef gfx_state_dirty
#undef dyn_gfx_state_dirty
#undef fs_user_dirty

int
main(void)
{
   test_disabled();
   fflush(stdout);
   test_enabled_nequal();
   fflush(stdout);
   test_enabled_equal();
   fflush(stdout);
   test_inherited();
   fflush(stdout);
   test_while_loop();
   fflush(stdout);
   test_suppressed();
   fflush(stdout);
   test_prims_generated_direct();
   fflush(stdout);
   test_layer_plan_policy();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
