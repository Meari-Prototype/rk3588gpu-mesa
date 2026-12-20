/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 间接执行的守卫、推常量补丁与顶点缓冲补丁的单测（csf/panvk_cond_render.h 的
 * guard，csf/panvk_istat.h 的推常量偏移、panvk_istat_emit_push_patch 与
 * panvk_istat_emit_vb_patch）。
 *
 * 自己建一个 96 个寄存器的命令流构造器，用与驱动相同的一对暂存寄存器（82 号 =
 * 暂存 16 号存值、80 号 = 暂存 14 号存地址）调开始与结束函数，再用主机上的命令流
 * 求值器（tests/panvk_cs_eval.h）逐条执行，核对：
 *   1. 求值器自检：每种指令一条小程序，结果与手写的期望相同；
 *   2. 计数守卫：包住一条写标记的 STORE，count 取 0、1、2、9、0xFFFFFFFF，序号 i
 *      取 0、1、3、8、9，标记是否写入与按 count > i 算出的期望一致；另核立即数 i+1 与
 *      -(i+1) 在指令里；
 *   3. 索引格式守卫：Format 取 42、57、0、41、0xFFFFFFFF，32 位那一遍只在 42 时
 *      执行，16 位那一遍相反；
 *   4. 三者组合：谓词值为 0 时一律跳过，为 1 且计数大于 i 时执行；
 *   5. 都不开：输出与不包装时逐字相同、条数相同；
 *   6. 推常量补丁：三个图形与计算着色器加一个光追管线自己的着色器（六个光追阶段共用
 *      一块推常量、系统值先占若干 64 位字）各按自己读到的推常量字收到本条命令的值，
 *      块里其余字不变；没有命中的项、状态不生效、目的双字不在这块读到的字上时一条
 *      指令也不录；递增常量一项的目的双字收到本条命令的序号（0、1、2 逐条），块里
 *      别的字不动，状态不生效、表里没有这一项、表为空时什么也不写；
 *   7. 顶点缓冲补丁：命令里的地址、大小与步长落到驱动集的缓冲描述符与属性描述
 *      符上，地址为 0 时写全零缓冲与取零格式，其余字不变；没有顶点缓冲项或状态
 *      不生效时一条指令也不录；
 *   8. 起始实例修正：只有被改写的槽上的逐实例属性要加偏移；派发的参数（驱动集地址、
 *      绘制参数地址、位置号掩码、是否带索引）与派发条件。内核的算式（起始实例 ×
 *      步长）在主机上算不了，由探针 istat_instance 在开发板判；派发位置（本条命令
 *      的 RUN_IDVS 之前）由代码核对。
 *   9. 开发板的两组签名：探针 istat_vb（三条命令、槽 0 步长 12、20、第三条槽 1
 *      地址为 0）与 istat_instance（槽 1 步长 8 与 16、起始实例 1 与 2）的参数逐条
 *      补进各自的驱动集；起始实例修正派发之后重写图形状态时沿用驱动集的区间。
 *      派发之后重写 IDVS 寄存器的次序在主机上不能执行（要真的派发预编译内核），由
 *      探针在开发板判定。
 *
 * 期望值与算式：计数守卫在 count > i 时执行，否则跳过；索引格式守卫看 Format 的
 * 32 位格式位，32 位那一遍只在 Format=42（R32_UINT）时执行、16 位那一遍相反；空
 * 视图按 panvk_vX_cmd_draw.c 的 CmdBindIndexBuffer2 写空索引缓冲（0x1000、0），顶点
 * 缓冲地址为 0 时写设备级全零顶点缓冲（PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE=64）并换取零
 * 格式。其余按补丁表的目的双字与驱动集里描述符的 32 字节步长逐项算出。
 */
// 文档：D12-X12-ISTAT

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "genxml/cs_builder.h"

#include "pan_format.h"

#include "csf/panvk_cond_render.h"
#include "csf/panvk_istat.h"

#include "panvk_cs_eval.h"

/* 暂存寄存器的物理号：暂存 16 号 = 66 + 16、暂存 14 号 = 66 + 14。 */
#define VAL_REG 82u
#define ADDR_REG 80u
#define INHERIT_REG 90u
#define INHERIT_FLAG_OFFSET 0x40u

/* 求值器用的 GPU 地址：互不重叠。 */
#define COUNT_ADDR 0x00001000u
#define FORMAT_ADDR 0x00002000u
#define PREDICATE_ADDR 0x00003000u
#define MARKER_ADDR 0x00004000u
#define LOAD_ADDR 0x00005000u
#define STORE_ADDR 0x00006000u

/* 标记的值与初值：初值不为 0，未写入时能分辨。 */
#define MARKER_VALUE 0xa5a5a5a5u
#define MARKER_INIT 0x00000000u

/* 求值器的缓冲容量：索引缓冲的补丁把字节数右移 1 或 2 位，一段命令流里约两百条
 * 指令；两遍的用例录两份，条数比原来那些用例多。 */
#define MAX_OUTPUT_SIZE 4096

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

typedef void (*emit_fn)(struct cs_builder *b);

static void
emit_marker(struct cs_builder *b)
{
   cs_move64_to(b, cs_reg64(b, 44), MARKER_ADDR);
   cs_store32(b, cs_reg32(b, 42), cs_reg64(b, 44), 0);
}

/* 建一条命令流。wrap 为真时用 cond 包住 body；返回条数，构造器拒绝时返回 0。 */
static unsigned
build_stream(uint64_t *out, const struct panvk_cond_render_state *cond,
             bool wrap, emit_fn body)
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
      panvk_cond_render_wrap(&b, cond, cs_reg32(&b, VAL_REG),
                             cs_reg64(&b, ADDR_REG), cs_reg64(&b, INHERIT_REG),
                             INHERIT_FLAG_OFFSET) {
         body(&b);
      }
   } else {
      body(&b);
   }

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 执行一条命令流；失败时打印求值器给出的原因。 */
static bool
run_stream(struct panvk_cs_eval *eval, const uint64_t *instrs, unsigned count,
           const char *name)
{
   if (!panvk_cs_eval_run(eval, instrs, count)) {
      printf("FAIL %s: the evaluator stopped: %s\n", name,
             eval->error == NULL ? "(no reason)" : eval->error);
      failures++;
      return false;
   }

   return true;
}

/* 求值器自检：每种指令一条小程序，结果与手写的期望相同。 */
static void
emit_move32(struct cs_builder *b)
{
   cs_move32_to(b, cs_reg32(b, 5), 0x12345678u);
}

static void
emit_move48(struct cs_builder *b)
{
   cs_move48_to(b, cs_reg64(b, 6), 0x123456789abcul);
}

static void
emit_add32(struct cs_builder *b)
{
   cs_move32_to(b, cs_reg32(b, 8), 100);
   cs_add32(b, cs_reg32(b, 8), cs_reg32(b, 8), -30);
}

static void
emit_add64(struct cs_builder *b)
{
   cs_move48_to(b, cs_reg64(b, 10), 0x0000000100000002ull);
   cs_add64(b, cs_reg64(b, 10), cs_reg64(b, 10), -1);
}

static void
emit_umin32(struct cs_builder *b)
{
   cs_move32_to(b, cs_reg32(b, 12), 5);
   cs_move32_to(b, cs_reg32(b, 13), 9);
   cs_umin32(b, cs_reg32(b, 14), cs_reg32(b, 12), cs_reg32(b, 13));
   cs_umin32(b, cs_reg32(b, 15), cs_reg32(b, 13), cs_reg32(b, 12));
}

static void
emit_load(struct cs_builder *b)
{
   cs_move64_to(b, cs_reg64(b, 30), LOAD_ADDR);
   cs_load32_to(b, cs_reg32(b, 32), cs_reg64(b, 30), 4);
}

static void
emit_store(struct cs_builder *b)
{
   cs_move64_to(b, cs_reg64(b, 34), STORE_ADDR);
   cs_move32_to(b, cs_reg32(b, 36), 0xcafebabeu);
   cs_store32(b, cs_reg32(b, 36), cs_reg64(b, 34), 4);
}

static void
emit_branch(struct cs_builder *b)
{
   cs_if(b, MALI_CS_CONDITION_NEQUAL, cs_reg32(b, 20))
      cs_move32_to(b, cs_reg32(b, 22), 1);
}

static void
emit_compute(struct cs_builder *b)
{
   cs_run_compute(b, 1, MALI_TASK_AXIS_X, (struct cs_shader_res_sel){0});
}

static void
test_evaluator(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   static uint32_t load_mem[4] = {0x11111111u, 0x22222222u, 0x33333333u,
                                  0x44444444u};
   static uint32_t store_mem[4];
   struct panvk_cs_eval eval;
   unsigned count;

   /* MOVE32、MOVE48：寄存器原样得到立即数。 */
   count = build_stream(instrs, NULL, false, emit_move32);
   CHECK(count != 0, "move32: the builder produced an empty stream");
   panvk_cs_eval_init(&eval);
   if (run_stream(&eval, instrs, count, "move32"))
      CHECK(eval.regs[5] == 0x12345678u, "move32: r5 is 0x%08x",
            eval.regs[5]);

   count = build_stream(instrs, NULL, false, emit_move48);
   panvk_cs_eval_init(&eval);
   if (run_stream(&eval, instrs, count, "move48")) {
      CHECK(eval.regs[6] == 0x56789abcu && eval.regs[7] == 0x00001234u,
            "move48: r6/r7 are 0x%08x 0x%08x", eval.regs[6], eval.regs[7]);
   }

   /* ADD_IMMEDIATE32：有符号立即数按模 2^32 加。 */
   count = build_stream(instrs, NULL, false, emit_add32);
   panvk_cs_eval_init(&eval);
   if (run_stream(&eval, instrs, count, "add32"))
      CHECK(eval.regs[8] == 70, "add32: r8 is %d", (int)eval.regs[8]);

   /* ADD_IMMEDIATE64：低 32 位回绕进高 32 位。 */
   count = build_stream(instrs, NULL, false, emit_add64);
   panvk_cs_eval_init(&eval);
   if (run_stream(&eval, instrs, count, "add64")) {
      CHECK(eval.regs[10] == 0x00000001u && eval.regs[11] == 0x00000001u,
            "add64: r10/r11 are 0x%08x 0x%08x", eval.regs[10], eval.regs[11]);
   }

   /* COMPARE_SELECT32（UMIN32）：两个方向都取小的那个。 */
   count = build_stream(instrs, NULL, false, emit_umin32);
   panvk_cs_eval_init(&eval);
   if (run_stream(&eval, instrs, count, "umin32")) {
      CHECK(eval.regs[14] == 5 && eval.regs[15] == 5,
            "umin32: r14/r15 are %u %u", eval.regs[14], eval.regs[15]);
   }

   /* LOAD_MULTIPLE：地址寄存器的两个 32 位合成 GPU 地址，加有符号偏移。 */
   count = build_stream(instrs, NULL, false, emit_load);
   panvk_cs_eval_init(&eval);
   if (panvk_cs_eval_add_mem(&eval, LOAD_ADDR, load_mem, sizeof(load_mem)) &&
       run_stream(&eval, instrs, count, "load32"))
      CHECK(eval.regs[32] == 0x22222222u, "load32: r32 is 0x%08x",
            eval.regs[32]);

   /* STORE_MULTIPLE：与载入同一种地址算法。 */
   count = build_stream(instrs, NULL, false, emit_store);
   panvk_cs_eval_init(&eval);
   memset(store_mem, 0, sizeof(store_mem));
   if (panvk_cs_eval_add_mem(&eval, STORE_ADDR, store_mem, sizeof(store_mem)) &&
       run_stream(&eval, instrs, count, "store32")) {
      CHECK(store_mem[0] == 0 && store_mem[1] == 0xcafebabeu &&
               store_mem[2] == 0 && store_mem[3] == 0,
            "store32: the words are %08x %08x %08x %08x", store_mem[0],
            store_mem[1], store_mem[2], store_mem[3]);
   }

   /* BRANCH：条件（非零）不成立时跳过被包住的 MOVE32，成立时执行。 */
   count = build_stream(instrs, NULL, false, emit_branch);

   panvk_cs_eval_init(&eval);
   if (run_stream(&eval, instrs, count, "branch skipped"))
      CHECK(eval.regs[22] == 0, "branch skipped: r22 is %u", eval.regs[22]);

   panvk_cs_eval_init(&eval);
   eval.regs[20] = 1;
   if (run_stream(&eval, instrs, count, "branch taken"))
      CHECK(eval.regs[22] == 1, "branch taken: r22 is %u", eval.regs[22]);

   /* RUN_*：记一次发作业事件，不执行作业本身。 */
   count = build_stream(instrs, NULL, false, emit_compute);
   panvk_cs_eval_init(&eval);
   if (run_stream(&eval, instrs, count, "run compute")) {
      CHECK(eval.event_count == 1 &&
               eval.events[0].opcode == MALI_CS_OPCODE_RUN_COMPUTE,
            "run compute: %u event(s)", eval.event_count);
   }
}

/* 计数守卫的立即数：i+1 写进地址寄存器的低半，加法立即数是 -(i+1) 的位型。 */
static void
check_count_immediates(const uint64_t *instrs, unsigned count, uint32_t index,
                       const char *name)
{
   unsigned next_moves = 0;
   unsigned subtracts = 0;

   for (unsigned k = 0; k < count; k++) {
      pan_cast_and_unpack(&instrs[k], CS_BASE, base);

      if (base.opcode == MALI_CS_OPCODE_MOVE32) {
         pan_cast_and_unpack(&instrs[k], CS_MOVE32, move);

         if (move.destination == ADDR_REG) {
            next_moves++;
            CHECK(move.immediate == (uint64_t)(index + 1u),
                  "%s: MOVE32 immediate is %u, want %u", name,
                  (unsigned)move.immediate, index + 1u);
         }
      } else if (base.opcode == MALI_CS_OPCODE_ADD_IMMEDIATE32) {
         pan_cast_and_unpack(&instrs[k], CS_ADD_IMM32, add);

         if (add.destination == VAL_REG && add.source == VAL_REG) {
            subtracts++;
            CHECK(add.immediate == (int32_t)(0u - (index + 1u)),
                  "%s: ADD_IMM32 immediate is %d, want %d", name,
                  (int)add.immediate, (int)(int32_t)(0u - (index + 1u)));
         }
      }
   }

   CHECK(next_moves == 1 && subtracts == 1,
         "%s: %u MOVE32 into the address register and %u subtract(s), want 1 "
         "each",
         name, next_moves, subtracts);
}

/* 一次计数守卫的执行：返回标记是否写入。 */
static bool
run_count_guard(uint32_t count_value, uint32_t index, const char *name)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   uint32_t count_mem = count_value;
   uint32_t marker = MARKER_INIT;
   const struct panvk_cond_render_state cond = {
      .guard = {
         .count = true,
         .count_addr = COUNT_ADDR,
         .index = index,
      },
   };
   const unsigned count = build_stream(instrs, &cond, true, emit_marker);

   CHECK(count != 0, "%s: the builder produced an empty stream", name);
   if (count == 0)
      return false;

   check_count_immediates(instrs, count, index, name);

   struct panvk_cs_eval eval;

   panvk_cs_eval_init(&eval);
   eval.regs[42] = MARKER_VALUE;

   if (!panvk_cs_eval_add_mem(&eval, COUNT_ADDR, &count_mem,
                              sizeof(count_mem)) ||
       !panvk_cs_eval_add_mem(&eval, MARKER_ADDR, &marker, sizeof(marker))) {
      CHECK(false, "%s: registering the test memory failed: %s", name,
            eval.error);
      return false;
   }

   const bool ran = run_stream(&eval, instrs, count, name);

   CHECK(ran, "%s: the stream did not run to the end", name);
   return marker == MARKER_VALUE;
}

/* 计数守卫：count 与 i 的每个组合，标记是否写入与按 count > i 算出的期望一致。 */
static void
test_count_guard(void)
{
   static const uint32_t counts[] = {0, 1, 2, 9, 0xffffffffu};
   static const uint32_t indexes[] = {0, 1, 3, 8, 9};
   /* 计数守卫的 run/skip：[count][i]，true 为 run（count > i 时执行）。 */
   static const bool want_run[5][5] = {
      {false, false, false, false, false},
      {true, false, false, false, false},
      {true, true, false, false, false},
      {true, true, true, true, false},
      {true, true, true, true, true},
   };

   for (unsigned c = 0; c < 5; c++) {
      for (unsigned i = 0; i < 5; i++) {
         char name[64];

         snprintf(name, sizeof(name), "count=%u i=%u", counts[c], indexes[i]);
         CHECK(run_count_guard(counts[c], indexes[i], name) == want_run[c][i],
               "%s: the marker %s, the table says %s", name,
               want_run[c][i] ? "was not written" : "was written",
               want_run[c][i] ? "run" : "skip");
      }
   }
}

/* 一次格式守卫的执行：返回标记是否写入。 */
static bool
run_format_guard(uint32_t format, bool want32, const char *name)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   uint32_t format_mem = format;
   uint32_t marker = MARKER_INIT;
   const struct panvk_cond_render_state cond = {
      .guard = {
         .fmt = true,
         .fmt_addr = FORMAT_ADDR,
         .want32 = want32,
      },
   };
   const unsigned count = build_stream(instrs, &cond, true, emit_marker);

   CHECK(count != 0, "%s: the builder produced an empty stream", name);
   if (count == 0)
      return false;

   struct panvk_cs_eval eval;

   panvk_cs_eval_init(&eval);
   eval.regs[42] = MARKER_VALUE;

   if (!panvk_cs_eval_add_mem(&eval, FORMAT_ADDR, &format_mem,
                              sizeof(format_mem)) ||
       !panvk_cs_eval_add_mem(&eval, MARKER_ADDR, &marker, sizeof(marker))) {
      CHECK(false, "%s: registering the test memory failed: %s", name,
            eval.error);
      return false;
   }

   const bool ran = run_stream(&eval, instrs, count, name);

   CHECK(ran, "%s: the stream did not run to the end", name);
   return marker == MARKER_VALUE;
}

/* 格式守卫：42 走 32 位那一遍，57、0、41 与 0xFFFFFFFF 走 16 位那一遍。 */
static void
test_format_guard(void)
{
   static const uint32_t formats[] = {42, 57, 0, 41, 0xffffffffu};
   /* pass 一列是 32 位那一遍：只有 42（R32_UINT）为真。 */
   static const bool pass32[5] = {true, false, false, false, false};

   for (unsigned f = 0; f < 5; f++) {
      char name[64];

      snprintf(name, sizeof(name), "format=%u pass 32", formats[f]);
      CHECK(run_format_guard(formats[f], true, name) == pass32[f],
            "%s: the marker is not what the table says", name);

      snprintf(name, sizeof(name), "format=%u pass 16", formats[f]);
      CHECK(run_format_guard(formats[f], false, name) != pass32[f],
            "%s: the marker is not what the table says", name);
   }
}

/* 三者组合：谓词值为 0 时一律跳过，为 1 且计数大于 i 时执行。 */
static void
test_combined(void)
{
   static const struct {
      uint32_t predicate;
      uint32_t count;
      uint32_t index;
      bool run;
   } cases[] = {
      {0, 0, 0, false},   {0, 9, 3, false}, {1, 0, 0, false},
      {1, 2, 1, true},    {1, 2, 3, false}, {1, 9, 8, true},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      static uint64_t instrs[MAX_OUTPUT_SIZE];
      uint32_t count_mem = cases[c].count;
      uint32_t predicate_mem = cases[c].predicate;
      uint32_t marker = MARKER_INIT;
      char name[64];
      const struct panvk_cond_render_state cond = {
         .enabled = true,
         .addr = PREDICATE_ADDR,
         .exec_cond = MALI_CS_CONDITION_NEQUAL,
         .guard = {
            .count = true,
            .count_addr = COUNT_ADDR,
            .index = cases[c].index,
         },
      };
      const unsigned count = build_stream(instrs, &cond, true, emit_marker);

      snprintf(name, sizeof(name), "predicate=%u count=%u i=%u",
               cases[c].predicate, cases[c].count, cases[c].index);

      CHECK(count != 0, "%s: the builder produced an empty stream", name);
      if (count == 0)
         continue;

      struct panvk_cs_eval eval;

      panvk_cs_eval_init(&eval);
      eval.regs[42] = MARKER_VALUE;

      if (!panvk_cs_eval_add_mem(&eval, PREDICATE_ADDR, &predicate_mem,
                                 sizeof(predicate_mem)) ||
          !panvk_cs_eval_add_mem(&eval, COUNT_ADDR, &count_mem,
                                 sizeof(count_mem)) ||
          !panvk_cs_eval_add_mem(&eval, MARKER_ADDR, &marker,
                                 sizeof(marker))) {
         CHECK(false, "%s: registering the test memory failed: %s", name,
               eval.error);
         continue;
      }

      if (!run_stream(&eval, instrs, count, name))
         continue;

      CHECK((marker == MARKER_VALUE) == cases[c].run,
            "%s: the marker is %s, want %s", name,
            marker == MARKER_VALUE ? "written" : "not written",
            cases[c].run ? "written" : "not written");
   }
}

/* 都不开：输出与不包装时逐字相同、条数相同。 */
static void
test_disabled(void)
{
   static uint64_t plain[MAX_OUTPUT_SIZE];
   static uint64_t wrapped[MAX_OUTPUT_SIZE];
   const struct panvk_cond_render_state cond = {0};

   const unsigned plain_count = build_stream(plain, &cond, false, emit_marker);
   const unsigned wrapped_count =
      build_stream(wrapped, &cond, true, emit_marker);

   CHECK(plain_count != 0 && plain_count == wrapped_count,
         "disabled: plain %u instruction(s), wrapped %u, want the same count",
         plain_count, wrapped_count);
   CHECK(memcmp(plain, wrapped, plain_count * sizeof(plain[0])) == 0,
         "disabled: the wrapped stream differs from the plain stream");

   /* 只有守卫时，第一条指令是往地址寄存器载入计数地址的 MOVE48。 */
   {
      static uint64_t counted[MAX_OUTPUT_SIZE];
      const struct panvk_cond_render_state only_count = {
         .guard = {.count = true, .count_addr = COUNT_ADDR, .index = 3},
      };
      const unsigned count = build_stream(counted, &only_count, true,
                                          emit_marker);

      CHECK(count > plain_count, "count guard: %u instruction(s), want more "
                                 "than the %u of the unwrapped stream",
            count, plain_count);
      if (count > 0) {
         pan_cast_and_unpack(&counted[0], CS_MOVE48, move);

         CHECK(move.opcode == MALI_CS_OPCODE_MOVE48 &&
                  move.destination == ADDR_REG &&
                  move.immediate == COUNT_ADDR,
               "count guard: instr 0 does not load the count address into "
               "r%u",
               ADDR_REG);
      }
   }
}

/* 推常量字的补丁：补丁表取四个推常量项（目的双字 5、6、2、3，
 * 源偏移 0、4、8、12），命令内存的四个字与块的每个字取不同的值。 */
#define PATCH_CMD_ADDR 0x00007000u
#define PATCH_BLOCK_ADDR 0x00008000u
#define PATCH_BLOCK_WORDS 16u
#define PATCH_DATA_REG 4u
#define PATCH_CMD_REG 0u
#define PATCH_BLOCK_REG 2u

static const struct panvk_d3d12_istat_op s1_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 0, .dst = 5},
   {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 4, .dst = 6},
   {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 8, .dst = 2},
   {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 12, .dst = 3},
};

static const struct panvk_d3d12_istat_desc s1_desc = {
   .op_count = ARRAY_SIZE(s1_ops),
   .ops = s1_ops,
};

/* 三个着色器的 FAU 布局，以及 S1 的四个目的双字里各自读到的那两个
 * 落在块的哪个字节、取命令的第几个字。偏移按 panvk_istat_push_offset 的算式
 * （sysval 先占 sysval_count 个 64 位字，其后是读到的推常量字紧排）推出。
 * used_mask 的第 w 位置 1 表示读到第 w 个 64 位字（同一个位集，0～3 号对应推常量
 * 双字 0～7）。 */
struct patch_shader {
   const char *name;
   uint32_t sysval_count;
   uint32_t used_mask;
   uint32_t want_offset[2];
   uint32_t want_src_word[2];
};

/* 光追管线的着色器（RT-G、RT-H）：光追管线整条编成一个计算程序，六个光追阶段共用
 * 一块推常量，块的头部是 6 个 64 位系统值（派发表地址等），其后才是推常量字。两行
 * 各读到 S1 的两个目的双字，其余目的双字这一块不读。 */
static const struct patch_shader patch_shaders[] = {
   {"VS-A", 3, 0xdu, {36, 40}, {0, 1}},
   {"FS-B", 1, 0x2u, {8, 12}, {2, 3}},
   {"CS-C", 2, 0x3u, {24, 28}, {2, 3}},
   {"RT-G", 6, 0x2u, {48, 52}, {2, 3}},
   {"RT-H", 6, 0xcu, {52, 56}, {0, 1}},
};

/* 把 used_mask 展开成位集（64 位字的编号）。 */
static void
fill_used(BITSET_WORD *used, uint32_t used_mask)
{
   memset(used, 0, BITSET_BYTES(32));

   for (unsigned w = 0; w < 32; w++) {
      if (used_mask & (1u << w))
         BITSET_SET(used, w);
   }
}

/* 一条只含补丁的命令流，写法与打包处的钩子相同：状态生效且这块有读到的推常量字
 * 时才补。返回条数。 */
static unsigned
build_patch_stream(uint64_t *out, const struct panvk_istat_state *istat,
                   const BITSET_WORD *used, uint32_t sysval_count,
                   uint64_t block_addr)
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

   if (panvk_istat_push_patch_needed(istat, used)) {
      panvk_istat_emit_push_patch(&b, istat->desc, used, sysval_count,
                                  block_addr, istat->cmd_addr,
                                  cs_reg32(&b, PATCH_DATA_REG),
                                  cs_reg64(&b, PATCH_CMD_REG),
                                  cs_reg64(&b, PATCH_BLOCK_REG));
   }

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 推常量字在块里的字节偏移：按 panvk_istat_push_offset 的算式逐个核对。 */
static void
test_push_offset(void)
{
   /* 每个着色器的八个双字，-1 表示这块不读那个字。used_mask 的位与
    * patch_shaders 的同一项相同。 */
   static const struct {
      const char *name;
      uint32_t sysval_count;
      uint32_t used_mask;
      int32_t want[8];
   } cases[] = {
      {"VS-A", 3, 0xdu, {24, 28, -1, -1, 32, 36, 40, 44}},
      {"FS-B", 1, 0x2u, {-1, -1, 8, 12, -1, -1, -1, -1}},
      {"CS-C", 2, 0x3u, {16, 20, 24, 28, -1, -1, -1, -1}},
   };

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      BITSET_DECLARE(used, 32);

      fill_used(used, cases[c].used_mask);

      for (uint32_t d = 0; d < 8; d++) {
         if (cases[c].want[d] >= 0) {
            const uint32_t off =
               panvk_istat_push_offset(used, cases[c].sysval_count, d);

            CHECK(off == (uint32_t)cases[c].want[d],
                  "%s: d%u is at byte %u, the table says %d", cases[c].name, d,
                  off, cases[c].want[d]);
         }
      }
   }
}

/* 三个着色器各执行一遍补丁：命中的字收到本条命令的值，块里其余字不变。 */
static void
test_push_patch(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   /* 命令的四个字与块的初值都取不同的值：错的落点与没写的字都能分辨。 */
   static const uint32_t cmd[4] = {0x11111111u, 0x22222222u, 0x33333333u,
                                   0x44444444u};

   for (unsigned s = 0; s < ARRAY_SIZE(patch_shaders); s++) {
      const struct patch_shader *sh = &patch_shaders[s];
      const struct panvk_istat_state istat = {
         .active = true,
         .desc = &s1_desc,
         .cmd_addr = PATCH_CMD_ADDR,
         .index = 0,
      };
      uint32_t patch_cmd[4];
      uint32_t block[PATCH_BLOCK_WORDS];
      uint32_t want[PATCH_BLOCK_WORDS];
      BITSET_DECLARE(used, 32);
      struct panvk_cs_eval eval;

      memset(used, 0, sizeof(used));
      fill_used(used, sh->used_mask);

      memcpy(patch_cmd, cmd, sizeof(patch_cmd));
      for (unsigned w = 0; w < PATCH_BLOCK_WORDS; w++)
         block[w] = want[w] = 0xa0000000u + w;

      for (unsigned k = 0; k < 2; k++)
         want[sh->want_offset[k] / 4] = cmd[sh->want_src_word[k]];

      const unsigned count = build_patch_stream(instrs, &istat, used,
                                                sh->sysval_count,
                                                PATCH_BLOCK_ADDR);

      CHECK(count != 0, "%s: the patch produced an empty stream", sh->name);
      if (count == 0)
         continue;

      panvk_cs_eval_init(&eval);
      if (!panvk_cs_eval_add_mem(&eval, PATCH_CMD_ADDR, patch_cmd,
                                 sizeof(patch_cmd)) ||
          !panvk_cs_eval_add_mem(&eval, PATCH_BLOCK_ADDR, block,
                                 sizeof(block))) {
         CHECK(false, "%s: registering the test memory failed: %s", sh->name,
               eval.error);
         continue;
      }

      if (!run_stream(&eval, instrs, count, sh->name))
         continue;

      for (unsigned w = 0; w < PATCH_BLOCK_WORDS; w++) {
         CHECK(block[w] == want[w],
               "%s: block word %u is 0x%08x, want 0x%08x", sh->name, w,
               block[w], want[w]);
      }
   }
}

/* 没有命中的项、状态不生效：一条指令也不录。 */
static void
test_push_patch_skipped(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   const struct panvk_istat_state active = {
      .active = true,
      .desc = &s1_desc,
      .cmd_addr = PATCH_CMD_ADDR,
      .index = 0,
   };
   const struct panvk_istat_state inactive = {
      .active = false,
      .desc = &s1_desc,
      .cmd_addr = PATCH_CMD_ADDR,
      .index = 0,
   };
   /* 只读第 0 个 64 位字：S1 的目的双字 5、6 在字 2、3，2、3 在字 1，都不命中。 */
   BITSET_DECLARE(only_word0, 32);
   /* VS-A 的位集：状态不生效时有命中也不录，用它与 no_hit 对照。 */
   BITSET_DECLARE(with_hits, 32);

   memset(only_word0, 0, sizeof(only_word0));
   BITSET_SET(only_word0, 0);
   fill_used(with_hits, patch_shaders[0].used_mask);

   const unsigned baseline = build_patch_stream(instrs, &inactive, only_word0, 0,
                                                PATCH_BLOCK_ADDR);
   const unsigned no_hit = build_patch_stream(instrs, &active, only_word0, 3,
                                              PATCH_BLOCK_ADDR);
   const unsigned off = build_patch_stream(instrs, &inactive, with_hits, 3,
                                           PATCH_BLOCK_ADDR);

   CHECK(baseline == 0, "inactive: %u instruction(s), want 0", baseline);
   CHECK(no_hit == baseline,
         "no hit: %u instruction(s), want the %u of the inactive state", no_hit,
         baseline);
   CHECK(off == baseline,
         "inactive with hits: %u instruction(s), want the %u of the inactive "
         "state",
         off, baseline);

   /* 光追管线的着色器（系统值 6 个）只读到第 0 个 64 位字：补丁表的目的双字 5、6、
    * 2、3 都在这一块读到的字之外（表外），一条指令也不录。 */
   {
      BITSET_DECLARE(rt_word0, 32);

      fill_used(rt_word0, 0x1u);

      const unsigned outside =
         build_patch_stream(instrs, &active, rt_word0, 6, PATCH_BLOCK_ADDR);

      CHECK(outside == baseline,
            "ray tracing block, table outside: %u instruction(s), want the %u "
            "of the inactive state",
            outside, baseline);
   }
}

/* 补丁的目标（间接光追派发一项）：rt_variant 为空时不限定，任何着色器的块都补；
 * 非空时只补光追管线自己的那一个变体——换算三个维度的内部计算着色器不补。 */
static void
test_push_patch_targets(void)
{
   /* 两块内存只用来取两个不同的地址：本头按不透明指针比较，不看内容。 */
   static const unsigned char block[2];
   const void *const rt_block = &block[0];
   const void *const other_block = &block[1];
   const struct panvk_istat_state unlimited = {
      .active = true,
      .desc = &s1_desc,
   };
   const struct panvk_istat_state rays = {
      .active = true,
      .desc = &s1_desc,
      .rt_variant = (const struct panvk_shader_variant *)rt_block,
   };

   CHECK(panvk_istat_push_patch_targets(&unlimited, rt_block),
         "no target: the ray tracing block is patched");
   CHECK(panvk_istat_push_patch_targets(&unlimited, other_block),
         "no target: every other block is patched too");
   CHECK(panvk_istat_push_patch_targets(&rays, rt_block),
         "ray tracing target: its own block is patched");
   CHECK(!panvk_istat_push_patch_targets(&rays, other_block),
         "ray tracing target: the conversion block is not patched");
}

/* ---- 递增常量（补丁表的 INCR 项）--------------------------------------- */

/* 补丁表三项：两个推常量字（目的双字 2、3）与一项递增常量（目的双字 4）。三条命令
 * 的序号 0、1、2 逐条写进第 4 个双字，块里别的字不动；状态不生效、表里没有 INCR 项、
 * 表为空时什么也不写。 */
static const struct panvk_d3d12_istat_op incr_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 0, .dst = 2},
   {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 4, .dst = 3},
   {.kind = PANVK_D3D12_ISTAT_INCR, .src_offset = 8, .dst = 4},
};

static const struct panvk_d3d12_istat_desc incr_desc = {
   .op_count = ARRAY_SIZE(incr_ops),
   .ops = incr_ops,
};

static void
incr_fill(uint32_t *push)
{
   for (unsigned w = 0; w < PATCH_BLOCK_WORDS; w++)
      push[w] = 0xa5000000u + w;
}

static void
test_push_incrementing(void)
{
   uint32_t push[PATCH_BLOCK_WORDS];

   /* 三条命令的序号 0、1、2：只有目的双字 4 改，其余字是初值。 */
   for (unsigned index = 0; index < 3; index++) {
      const struct panvk_istat_state state = {
         .active = true,
         .desc = &incr_desc,
         .cmd_addr = PATCH_CMD_ADDR,
         .index = index,
      };

      incr_fill(push);
      CHECK(panvk_istat_push_set_incrementing(&state, push),
            "incrementing constant: command %u is written in", index);
      CHECK(push[4] == index,
            "incrementing constant: command %u put %u in dword 4, want %u",
            index, push[4], index);
      for (unsigned w = 0; w < PATCH_BLOCK_WORDS; w++) {
         if (w == 4)
            continue;
         CHECK(push[w] == 0xa5000000u + w,
               "incrementing constant: command %u touched dword %u", index, w);
      }
   }

   /* 状态不生效：什么也不写。 */
   {
      const struct panvk_istat_state inactive = {
         .active = false,
         .desc = &incr_desc,
         .index = 3,
      };

      incr_fill(push);
      CHECK(!panvk_istat_push_set_incrementing(&inactive, push),
            "inactive: no incrementing constant is written");
      CHECK(push[4] == 0xa5000004u, "inactive: dword 4 is untouched");
   }

   /* 表里没有 INCR 项（S1 的四个推常量字）：什么也不写。 */
   {
      const struct panvk_istat_state no_incr = {
         .active = true,
         .desc = &s1_desc,
         .index = 3,
      };

      incr_fill(push);
      CHECK(!panvk_istat_push_set_incrementing(&no_incr, push),
            "no incrementing constant: nothing is written");
      for (unsigned w = 0; w < PATCH_BLOCK_WORDS; w++)
         CHECK(push[w] == 0xa5000000u + w,
               "no incrementing constant: dword %u is untouched", w);
   }

   /* 表为空：什么也不写。 */
   {
      const struct panvk_istat_state empty = {
         .active = true,
         .desc = NULL,
         .index = 3,
      };

      incr_fill(push);
      CHECK(!panvk_istat_push_set_incrementing(&empty, push),
            "no table: no incrementing constant is written");
      CHECK(push[4] == 0xa5000004u, "no table: dword 4 is untouched");
   }
}

/* ---- 顶点缓冲的补丁（描述符偏移见下，空视图见 panvk_vX_cmd_draw.c）---- */

/* 驱动集里缓冲描述符与属性描述符的字节偏移：每个描述符 32 字节，缓冲描述符在
 * (vb_offset + 槽号) × 32，Size 在 +4、Address 在 +8；属性在位置号 × 32，字 0 在
 * +0、Offset 在 +8、Stride 在 +16。 */
#define VB_DESC_SIZE 32u
#define VB_SIZE_OFFSET 4u
#define VB_ADDRESS_OFFSET 8u
#define VB_ATTRIB_WORD0_OFFSET 0u
#define VB_ATTRIB_OFFSET_OFFSET 8u
#define VB_ATTRIB_STRIDE_OFFSET 16u

#define VB_BUFFER_BYTE(vb_offset, slot) (((vb_offset) + (slot)) * VB_DESC_SIZE)
#define VB_ATTRIB_BYTE(location) ((location) * VB_DESC_SIZE)

/* vb_offset = dyn_bufs.count + MAX_VS_ATTRIBS + 1（MAX_VS_ATTRIBS 是 32）。 */
#define VB_OFFSET(dyn_bufs) ((dyn_bufs) + 33u)

/* 求值器的两段内存：一条命令的顶点缓冲视图，一份驱动集（覆盖到 dyn_bufs 2、槽 31
 * 的地址，字节 2128）。全零顶点缓冲只写它的地址，不落在求值器的内存里。 */
#define VB_CMD_ADDR 0x00009000u
#define VB_SET_ADDR 0x0000a000u
#define VB_SET_BYTES 2176u
#define VB_SET_WORDS (VB_SET_BYTES / 4u)
#define VB_ZERO_ADDR 0x01ff0000u
#define VB_ZERO_SIZE 64u

/* 驱动集的初值：每个字都不同，未写的字与写错落点都能分辨。 */
static void
vb_set_fill(uint32_t *set)
{
   for (unsigned w = 0; w < VB_SET_WORDS; w++)
      set[w] = 0xa0000000u + w;
}

static uint32_t
vb_set_get32(const uint32_t *set, uint32_t byte)
{
   return set[byte / 4];
}

static uint64_t
vb_set_get64(const uint32_t *set, uint32_t byte)
{
   uint64_t value;

   memcpy(&value, (const uint8_t *)set + byte, sizeof(value));
   return value;
}

static void
vb_set_put32(uint32_t *set, uint32_t byte, uint32_t value)
{
   set[byte / 4] = value;
}

static void
vb_set_put64(uint32_t *set, uint32_t byte, uint64_t value)
{
   memcpy((uint8_t *)set + byte, &value, sizeof(value));
}

/* 执行后整份驱动集与期望逐字相同。 */
static void
vb_set_check(const uint32_t *set, const uint32_t *want, const char *name)
{
   for (unsigned w = 0; w < VB_SET_WORDS; w++) {
      if (set[w] != want[w]) {
         CHECK(false, "%s: word %u (byte %u) is 0x%08x, want 0x%08x", name, w,
               w * 4, set[w], want[w]);
         return;
      }
   }
}

/* 取零那一份属性描述符的字 0：与驱动打包时的字段相同（类型、属性类型、偏移使
 * 能、格式），格式换成取零格式、偏移 0、步长 0。 */
static uint32_t
vb_zero_attrib_word0(void)
{
   struct mali_attribute_packed desc;

   pan_pack(&desc, ATTRIBUTE, cfg) {
      cfg.offset = 0;
      cfg.table = 0;
      cfg.buffer_index = VB_OFFSET(0) + 2;
      cfg.stride = 0;
      cfg.format = GENX(pan_format_from_pipe_format)(PIPE_FORMAT_R32_FLOAT)->hw;
      cfg.attribute_type = MALI_ATTRIBUTE_TYPE_1D;
      cfg.frequency = MALI_ATTRIBUTE_FREQUENCY_VERTEX;
      cfg.offset_enable = true;
   }

   return desc.opaque[0];
}

/* 槽 2 上的一个顶点缓冲项，视图在一条命令的偏移 0。 */
static const struct panvk_d3d12_istat_op vb_slot2_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_VB, .src_offset = 0, .dst = 2},
};

static const struct panvk_d3d12_istat_desc vb_slot2_desc = {
   .op_count = ARRAY_SIZE(vb_slot2_ops),
   .ops = vb_slot2_ops,
   .zero_vb_size = VB_ZERO_SIZE,
};

/* 槽 2 与槽 31 各一个顶点缓冲项：视图在一条命令的偏移 0 与 16（参数紧排）。 */
static const struct panvk_d3d12_istat_op vb_two_slots_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_VB, .src_offset = 0, .dst = 2},
   {.kind = PANVK_D3D12_ISTAT_VB, .src_offset = 16, .dst = 31},
};

static const struct panvk_d3d12_istat_desc vb_two_slots_desc = {
   .op_count = ARRAY_SIZE(vb_two_slots_ops),
   .ops = vb_two_slots_ops,
   .zero_vb_size = VB_ZERO_SIZE,
};

/* 只有推常量项的补丁表：没有顶点缓冲项。 */
static const struct panvk_d3d12_istat_op vb_push_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_PUSH32, .src_offset = 0, .dst = 5},
};

static const struct panvk_d3d12_istat_desc vb_push_desc = {
   .op_count = ARRAY_SIZE(vb_push_ops),
   .ops = vb_push_ops,
};

/* 一条顶点缓冲的补丁，写法与打包处的钩子相同：状态生效且表里有顶点缓冲项时才
 * 录。返回条数。 */
static unsigned
build_vb_patch_stream(uint64_t *out, const struct panvk_istat_state *istat,
                      const struct panvk_istat_vb_patch *patch,
                      uint32_t vb_offset, uint64_t set_addr)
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

   if (panvk_istat_vb_patch_needed(istat)) {
      panvk_istat_emit_vb_patch(&b, istat->desc, patch, vb_offset, set_addr,
                                istat->cmd_addr, VB_ZERO_ADDR, VB_ZERO_SIZE,
                                cs_reg32(&b, 60), cs_reg32(&b, 61),
                                cs_reg64(&b, 62), cs_reg64(&b, 64),
                                cs_reg64(&b, 66));
   }

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 运行一遍补丁：命令内存与驱动集都登记给求值器。 */
static bool
vb_patch_run(const struct panvk_istat_state *istat,
             const struct panvk_istat_vb_patch *patch, uint32_t vb_offset,
             uint32_t *cmd, uint32_t cmd_bytes, uint32_t *set,
             const char *name)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   struct panvk_cs_eval eval;
   const unsigned count =
      build_vb_patch_stream(instrs, istat, patch, vb_offset, VB_SET_ADDR);

   CHECK(count != 0, "%s: the patch produced an empty stream", name);
   if (count == 0)
      return false;

   panvk_cs_eval_init(&eval);
   if (!panvk_cs_eval_add_mem(&eval, VB_CMD_ADDR, cmd, cmd_bytes) ||
       !panvk_cs_eval_add_mem(&eval, VB_SET_ADDR, set, VB_SET_BYTES)) {
      CHECK(false, "%s: registering the test memory failed: %s", name,
            eval.error);
      return false;
   }

   return run_stream(&eval, instrs, count, name);
}

/* 地址不为 0：缓冲描述符写命令里的地址与大小，位置号 1 的属性步长写 20，字 0 与
 * Offset 不变；除数为 0 的位置号 3 步长写 0。数值按下面的描述符偏移与命令里的视图
 * 算出。 */
static void
test_vb_patch_loaded(void)
{
   /* 一条命令里的顶点缓冲视图：地址 0x0000001000030000、大小 4096、步长 20。 */
   uint32_t cmd[4] = {0x00030000u, 0x00000010u, 4096u, 20u};
   uint32_t set[VB_SET_WORDS];
   uint32_t want[VB_SET_WORDS];
   const uint32_t zero_word0 = vb_zero_attrib_word0();
   const struct panvk_istat_vb_patch patch = {
      .attrib_mask = BITFIELD_BIT(1) | BITFIELD_BIT(3),
      .attrib_slot = {[1] = 2, [3] = 2},
      .attrib_zero_word0 = {[1] = zero_word0, [3] = zero_word0},
      .attrib_stride_zero = {[3] = true},
   };
   const uint32_t vb_offset = VB_OFFSET(0);
   const struct panvk_istat_state istat = {
      .active = true,
      .desc = &vb_slot2_desc,
      .cmd_addr = VB_CMD_ADDR,
   };
   const uint32_t buffer_byte = VB_BUFFER_BYTE(vb_offset, 2);

   /* dyn_bufs 0、槽 2 的缓冲描述符在 (33 + 2) × 32 = 1120 字节。 */
   CHECK(buffer_byte == 1120, "loaded: the buffer descriptor is at byte %u, the "
                              "table says 1120", buffer_byte);

   vb_set_fill(set);
   memcpy(want, set, sizeof(want));

   if (!vb_patch_run(&istat, &patch, vb_offset, cmd, sizeof(cmd), set, "loaded"))
      return;

   CHECK(vb_set_get32(set, buffer_byte + VB_SIZE_OFFSET) == 4096,
         "loaded: Size is %u, want 4096 (byte %u)",
         vb_set_get32(set, buffer_byte + VB_SIZE_OFFSET),
         buffer_byte + VB_SIZE_OFFSET);
   CHECK(vb_set_get64(set, buffer_byte + VB_ADDRESS_OFFSET) ==
            0x0000001000030000ull,
         "loaded: Address is 0x%016" PRIx64 ", want 0x0000001000030000",
         vb_set_get64(set, buffer_byte + VB_ADDRESS_OFFSET));

   /* 位置号 1 的属性：字 0（格式）与 Offset 不变，Stride 是命令里的 20。 */
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_WORD0_OFFSET) ==
            0xa0000008u,
         "loaded: attribute 1 word 0 is 0x%08x, want it unchanged (0xa0000008)",
         vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_WORD0_OFFSET));
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_OFFSET_OFFSET) ==
            0xa000000au,
         "loaded: attribute 1 Offset is 0x%08x, want it unchanged (0xa000000a)",
         vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_OFFSET_OFFSET));
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET) == 20,
         "loaded: attribute 1 Stride is %u, want 20",
         vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET));

   /* 除数为 0 的属性：步长写 0，不写命令里的 20。 */
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(3) + VB_ATTRIB_STRIDE_OFFSET) == 0,
         "loaded: the zero-divisor attribute Stride is %u, want 0",
         vb_set_get32(set, VB_ATTRIB_BYTE(3) + VB_ATTRIB_STRIDE_OFFSET));

   /* 整份驱动集：补丁写的就是这几处，其余字不变。 */
   vb_set_put32(want, buffer_byte + VB_SIZE_OFFSET, 4096);
   vb_set_put64(want, buffer_byte + VB_ADDRESS_OFFSET, 0x0000001000030000ull);
   vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET, 20);
   vb_set_put32(want, VB_ATTRIB_BYTE(3) + VB_ATTRIB_STRIDE_OFFSET, 0);
   vb_set_check(set, want, "loaded");
}

/* 地址为 0：缓冲描述符写全零缓冲的地址与 64 字节，位置号 1 的属性字 0 换成取零格
 * 式那一份、Offset 与 Stride 写 0（描述符偏移见下；空顶点缓冲的写法同
 * panvk_vX_cmd_draw.c）。 */
static void
test_vb_patch_zero(void)
{
   uint32_t cmd[4] = {0, 0, 4096u, 20u};
   uint32_t set[VB_SET_WORDS];
   uint32_t want[VB_SET_WORDS];
   const uint32_t zero_word0 = vb_zero_attrib_word0();
   const struct panvk_istat_vb_patch patch = {
      .attrib_mask = BITFIELD_BIT(1),
      .attrib_slot = {[1] = 2},
      .attrib_zero_word0 = {[1] = zero_word0},
   };
   const uint32_t vb_offset = VB_OFFSET(0);
   const struct panvk_istat_state istat = {
      .active = true,
      .desc = &vb_slot2_desc,
      .cmd_addr = VB_CMD_ADDR,
   };
   const uint32_t buffer_byte = VB_BUFFER_BYTE(vb_offset, 2);

   vb_set_fill(set);
   memcpy(want, set, sizeof(want));

   if (!vb_patch_run(&istat, &patch, vb_offset, cmd, sizeof(cmd), set, "zero"))
      return;

   CHECK(vb_set_get64(set, buffer_byte + VB_ADDRESS_OFFSET) == VB_ZERO_ADDR,
         "zero: Address is 0x%016" PRIx64 ", want the zero vertex buffer "
         "(0x%08x)", vb_set_get64(set, buffer_byte + VB_ADDRESS_OFFSET),
         VB_ZERO_ADDR);
   CHECK(vb_set_get32(set, buffer_byte + VB_SIZE_OFFSET) == VB_ZERO_SIZE,
         "zero: Size is %u, want %u",
         vb_set_get32(set, buffer_byte + VB_SIZE_OFFSET), VB_ZERO_SIZE);

   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_WORD0_OFFSET) ==
            zero_word0,
         "zero: attribute 1 word 0 is 0x%08x, want the zero format 0x%08x",
         vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_WORD0_OFFSET),
         zero_word0);
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_OFFSET_OFFSET) == 0,
         "zero: attribute 1 Offset is %u, want 0",
         vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_OFFSET_OFFSET));
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET) == 0,
         "zero: attribute 1 Stride is %u, want 0",
         vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET));

   vb_set_put32(want, buffer_byte + VB_SIZE_OFFSET, VB_ZERO_SIZE);
   vb_set_put64(want, buffer_byte + VB_ADDRESS_OFFSET, VB_ZERO_ADDR);
   vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_WORD0_OFFSET, zero_word0);
   vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_OFFSET_OFFSET, 0);
   vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET, 0);
   vb_set_check(set, want, "zero");
}

/* 两个顶点缓冲项、dyn_bufs 2：槽 2 的视图有地址，槽 31 的地址为 0。槽 2 的缓冲描
 * 述符在字节 1184（大小 1188、地址 1192），槽 31 的在 2112（大小 2116、地址
 * 2120），属性按位置号落在 32 的倍数。 */
static void
test_vb_patch_two_slots(void)
{
   /* 前四个字是槽 2 的视图（偏移 0），后四个是槽 31 的（偏移 16，地址为 0）。 */
   uint32_t cmd[8] = {0x00040000u, 0x00000010u, 512u, 24u, 0, 0, 512u, 24u};
   uint32_t set[VB_SET_WORDS];
   uint32_t want[VB_SET_WORDS];
   const uint32_t zero_word0 = vb_zero_attrib_word0();
   const struct panvk_istat_vb_patch patch = {
      .attrib_mask = BITFIELD_BIT(1) | BITFIELD_BIT(5),
      .attrib_slot = {[1] = 2, [5] = 31},
      .attrib_zero_word0 = {[1] = zero_word0, [5] = zero_word0},
   };
   const uint32_t vb_offset = VB_OFFSET(2);
   const struct panvk_istat_state istat = {
      .active = true,
      .desc = &vb_two_slots_desc,
      .cmd_addr = VB_CMD_ADDR,
   };
   const uint32_t slot2_byte = VB_BUFFER_BYTE(vb_offset, 2);
   const uint32_t slot31_byte = VB_BUFFER_BYTE(vb_offset, 31);

   /* dyn_bufs 2 时槽 2 在 (35 + 2) × 32 = 1184、槽 31 在 (35 + 31) × 32 = 2112。 */
   CHECK(slot2_byte == 1184, "two slots: slot 2 is at byte %u, the table says "
                             "1184", slot2_byte);
   CHECK(slot31_byte == 2112, "two slots: slot 31 is at byte %u, the table says "
                              "2112", slot31_byte);

   vb_set_fill(set);
   memcpy(want, set, sizeof(want));

   if (!vb_patch_run(&istat, &patch, vb_offset, cmd, sizeof(cmd), set,
                     "two slots"))
      return;

   CHECK(vb_set_get64(set, slot2_byte + VB_ADDRESS_OFFSET) ==
            0x0000001000040000ull,
         "two slots: slot 2 Address is 0x%016" PRIx64,
         vb_set_get64(set, slot2_byte + VB_ADDRESS_OFFSET));
   CHECK(vb_set_get32(set, slot2_byte + VB_SIZE_OFFSET) == 512,
         "two slots: slot 2 Size is %u, want 512",
         vb_set_get32(set, slot2_byte + VB_SIZE_OFFSET));
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET) == 24,
         "two slots: attribute 1 Stride is %u, want 24",
         vb_set_get32(set, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET));

   /* 槽 31 的地址为 0：全零缓冲、取零格式、偏移与步长 0。 */
   CHECK(vb_set_get64(set, slot31_byte + VB_ADDRESS_OFFSET) == VB_ZERO_ADDR,
         "two slots: slot 31 Address is 0x%016" PRIx64 ", want the zero vertex "
         "buffer", vb_set_get64(set, slot31_byte + VB_ADDRESS_OFFSET));
   CHECK(vb_set_get32(set, slot31_byte + VB_SIZE_OFFSET) == VB_ZERO_SIZE,
         "two slots: slot 31 Size is %u, want %u",
         vb_set_get32(set, slot31_byte + VB_SIZE_OFFSET), VB_ZERO_SIZE);
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(5) + VB_ATTRIB_WORD0_OFFSET) ==
            zero_word0,
         "two slots: attribute 5 word 0 is 0x%08x, want the zero format 0x%08x",
         vb_set_get32(set, VB_ATTRIB_BYTE(5) + VB_ATTRIB_WORD0_OFFSET),
         zero_word0);
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(5) + VB_ATTRIB_OFFSET_OFFSET) == 0,
         "two slots: attribute 5 Offset is %u, want 0",
         vb_set_get32(set, VB_ATTRIB_BYTE(5) + VB_ATTRIB_OFFSET_OFFSET));
   CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(5) + VB_ATTRIB_STRIDE_OFFSET) == 0,
         "two slots: attribute 5 Stride is %u, want 0",
         vb_set_get32(set, VB_ATTRIB_BYTE(5) + VB_ATTRIB_STRIDE_OFFSET));

   vb_set_put32(want, slot2_byte + VB_SIZE_OFFSET, 512);
   vb_set_put64(want, slot2_byte + VB_ADDRESS_OFFSET, 0x0000001000040000ull);
   vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET, 24);
   vb_set_put32(want, slot31_byte + VB_SIZE_OFFSET, VB_ZERO_SIZE);
   vb_set_put64(want, slot31_byte + VB_ADDRESS_OFFSET, VB_ZERO_ADDR);
   vb_set_put32(want, VB_ATTRIB_BYTE(5) + VB_ATTRIB_WORD0_OFFSET, zero_word0);
   vb_set_put32(want, VB_ATTRIB_BYTE(5) + VB_ATTRIB_OFFSET_OFFSET, 0);
   vb_set_put32(want, VB_ATTRIB_BYTE(5) + VB_ATTRIB_STRIDE_OFFSET, 0);
   vb_set_check(set, want, "two slots");
}

/* 状态不生效、或补丁表里没有顶点缓冲项：一条指令也不录。 */
static void
test_vb_patch_skipped(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   const struct panvk_istat_vb_patch patch = {
      .attrib_mask = BITFIELD_BIT(1),
      .attrib_slot = {[1] = 2},
   };
   const struct panvk_istat_state inactive = {
      .active = false,
      .desc = &vb_slot2_desc,
      .cmd_addr = VB_CMD_ADDR,
   };
   const struct panvk_istat_state no_vb = {
      .active = true,
      .desc = &vb_push_desc,
      .cmd_addr = VB_CMD_ADDR,
   };
   const struct panvk_istat_state no_desc = {
      .active = true,
      .desc = NULL,
      .cmd_addr = VB_CMD_ADDR,
   };
   const struct panvk_istat_state with_vb = {
      .active = true,
      .desc = &vb_slot2_desc,
      .cmd_addr = VB_CMD_ADDR,
   };

   const unsigned off = build_vb_patch_stream(instrs, &inactive, &patch,
                                              VB_OFFSET(0), VB_SET_ADDR);
   const unsigned push = build_vb_patch_stream(instrs, &no_vb, &patch,
                                               VB_OFFSET(0), VB_SET_ADDR);
   const unsigned none = build_vb_patch_stream(instrs, &no_desc, &patch,
                                               VB_OFFSET(0), VB_SET_ADDR);
   const unsigned on = build_vb_patch_stream(instrs, &with_vb, &patch,
                                             VB_OFFSET(0), VB_SET_ADDR);

   CHECK(off == 0, "inactive: %u instruction(s), want 0", off);
   CHECK(push == 0, "no vertex buffer item: %u instruction(s), want 0", push);
   CHECK(none == 0, "no patch table: %u instruction(s), want 0", none);
   CHECK(on != 0, "with a vertex buffer item: the patch produced an empty "
                  "stream");
}

/* ---- 索引缓冲的补丁（格式、右移与空索引缓冲见下）---- */

/* 求值器的两段内存：一条索引缓冲视图（BufferLocation 8 字节、SizeInBytes 4、
 * Format 4）与一块 32 字节的内核参数。 */
#define IB_CMD_ADDR 0x0000b000u
#define IB_BLOCK_ADDR 0x0000c000u
#define IB_BLOCK_BYTES 32u
#define IB_BLOCK_WORDS (IB_BLOCK_BYTES / 4u)

/* 参数块里两个字段的字节偏移：地址在前、元素数在后，取两个不同的位置以便分辨写错
 * 落点。 */
#define IB_ADDR_OFFSET 8u
#define IB_COUNT_OFFSET 24u

/* 测试里当普通寄存器读写的一对：号与驱动的 IDVS INDEX_BUFFER（54、55）与
 * INDEX_BUFFER_SIZE（39）相同。 */
#define IB_ADDR_REG 54u
#define IB_SIZE_REG 39u

/* 补丁用的四个暂存寄存器，号与驱动的调用处相同：命令地址（读过之后改存块地址）、
 * 载入的缓冲地址、载入的字节数与商、右移的暂存。 */
#define IB_CMD_REG 0u
#define IB_VAL_REG 2u
#define IB_DATA_REG 4u
#define IB_TMP_REG 5u

static const struct panvk_d3d12_istat_op ib_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_IB, .src_offset = 0},
};

/* 一个索引缓冲项、两遍的图元重启取值不同（与前端按管线状态算出的情形相同）。 */
static const struct panvk_d3d12_istat_desc ib_desc = {
   .op_count = ARRAY_SIZE(ib_ops),
   .ops = ib_ops,
   .restart16 = true,
   .restart32 = false,
};

/* 建一条命令流：body 带一个上下文指针，wrap 为真时用 cond 包住整段。返回条数。 */
typedef void (*ib_emit_fn)(struct cs_builder *b, void *ctx);

static unsigned
build_ib_stream(uint64_t *out, const struct panvk_cond_render_state *cond,
                bool wrap, ib_emit_fn body, void *ctx)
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
      panvk_cond_render_wrap(&b, cond, cs_reg32(&b, VAL_REG),
                             cs_reg64(&b, ADDR_REG), cs_reg64(&b, INHERIT_REG),
                             INHERIT_FLAG_OFFSET) {
         body(&b, ctx);
      }
   } else {
      body(&b, ctx);
   }

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 右移的用例：输入放 4 号，原地右移（与驱动的调用处相同），结果抄到 60 号。 */
struct ib_shift_ctx {
   uint32_t input;
   unsigned bits;
};

static void
emit_ib_shift(struct cs_builder *b, void *ctx)
{
   const struct ib_shift_ctx *c = ctx;

   cs_move32_to(b, cs_reg32(b, IB_DATA_REG), c->input);
   panvk_istat_emit_shr(b, cs_reg32(b, IB_DATA_REG), cs_reg32(b, IB_DATA_REG),
                        cs_reg32(b, IB_TMP_REG), c->bits);
   cs_move_reg32(b, cs_reg32(b, 60), cs_reg32(b, IB_DATA_REG));
}

/* 右移：两种位数各十一个输入，结果是逻辑右移 1、2 位（高位补 0）。输入与结果都在
 * 运行期取自 volatile 变量，理由与起始实例那组用例的注释相同：常量输入会被 /O2 的
 * 构件折掉。 */
static volatile uint32_t rt_ib_shift_input[11] = {
   0x00000000u, 0x00000001u, 0x00000002u, 0x00000003u, 0x00000006u, 0x00000064u,
   0x00000258u, 0x7fffffffu, 0x80000000u, 0xfffffffeu, 0xffffffffu,
};

static volatile uint32_t rt_ib_shift1_want[11] = {
   0x00000000u, 0x00000000u, 0x00000001u, 0x00000001u, 0x00000003u, 0x00000032u,
   0x0000012cu, 0x3fffffffu, 0x40000000u, 0x7fffffffu, 0x7fffffffu,
};

static volatile uint32_t rt_ib_shift2_want[11] = {
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000001u, 0x00000019u,
   0x00000096u, 0x1fffffffu, 0x20000000u, 0x3fffffffu, 0x3fffffffu,
};

static volatile uint32_t rt_ib_shift_one = 1;
static volatile uint32_t rt_ib_shift_two = 2;

static void
test_ib_shift(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];

   for (unsigned bits = 0; bits < 2; bits++) {
      const unsigned shift = bits == 0 ? rt_ib_shift_one : rt_ib_shift_two;

      for (unsigned i = 0; i < ARRAY_SIZE(rt_ib_shift_input); i++) {
         struct ib_shift_ctx ctx = {
            .input = rt_ib_shift_input[i],
            .bits = shift,
         };
         const uint32_t want = shift == 1 ? rt_ib_shift1_want[i]
                                          : rt_ib_shift2_want[i];
         const unsigned count =
            build_ib_stream(instrs, NULL, false, emit_ib_shift, &ctx);
         struct panvk_cs_eval eval;

         CHECK(count != 0, "shift %u of 0x%08x: the patch produced an empty "
                           "stream", shift, ctx.input);
         if (count == 0)
            continue;

         panvk_cs_eval_init(&eval);
         if (!run_stream(&eval, instrs, count, "shift"))
            continue;

         CHECK(eval.regs[60] == want,
               "shift %u of 0x%08x is 0x%08x, the table says 0x%08x", shift,
               ctx.input, eval.regs[60], want);
      }
   }
}

/* 寄存器补丁的用例：先写占位（与 prepare_index_buffer 写 CPU 状态的两条 move 相同），
 * 再补本条命令的视图。 */
struct ib_regs_ctx {
   const struct panvk_istat_state *istat;
};

static void
emit_ib_regs(struct cs_builder *b, void *ctx)
{
   const struct ib_regs_ctx *c = ctx;

   /* 补丁不生效时一条指令也不录：占位是 prepare_index_buffer 写 CPU 状态的两条
    * move，只在这里作为"补丁之前的取值"出现。 */
   if (!panvk_istat_ib_patch_needed(c->istat))
      return;

   cs_move32_to(b, cs_reg32(b, IB_SIZE_REG), 0);
   cs_move64_to(b, cs_reg64(b, IB_ADDR_REG), PANVK_ISTAT_EMPTY_IB_ADDR);

   panvk_istat_emit_ib_regs(b, c->istat, cs_reg64(b, IB_ADDR_REG),
                            cs_reg32(b, IB_SIZE_REG), cs_reg64(b, IB_CMD_REG),
                            cs_reg64(b, IB_VAL_REG), cs_reg32(b, IB_DATA_REG));
}

/* 运行一遍寄存器补丁：命令的四个字登记给求值器，返回求值器状态。 */
static bool
ib_regs_run(uint32_t *cmd, uint32_t size_B, const char *name,
            struct panvk_cs_eval *eval)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   const struct panvk_istat_state istat = {
      .active = true,
      .desc = &ib_desc,
      .cmd_addr = IB_CMD_ADDR,
      .ib_size_B = size_B,
   };
   struct ib_regs_ctx ctx = {.istat = &istat};
   const unsigned count =
      build_ib_stream(instrs, NULL, false, emit_ib_regs, &ctx);

   CHECK(count != 0, "%s: the patch produced an empty stream", name);
   if (count == 0)
      return false;

   panvk_cs_eval_init(eval);
   if (!panvk_cs_eval_add_mem(eval, IB_CMD_ADDR, cmd, 4 * sizeof(uint32_t))) {
      CHECK(false, "%s: registering the test memory failed: %s", name,
            eval->error);
      return false;
   }

   return run_stream(eval, instrs, count, name);
}

/* 地址不为 0：两个寄存器是命令里的地址与字节数，占位被换掉。数值取命令里的地址
 * 与字节数。 */
static void
test_ib_regs_loaded(void)
{
   /* 一条命令里的索引缓冲视图：地址 0x0000001000040000、大小 600（16 位索引 300 个、
    * 32 位 150 个）。 */
   uint32_t cmd[4] = {0x00040000u, 0x00000010u, 600u, 42u};
   struct panvk_cs_eval eval;

   if (!ib_regs_run(cmd, 2, "ib regs loaded", &eval))
      return;

   CHECK(eval.regs[IB_ADDR_REG] == 0x00040000u &&
            eval.regs[IB_ADDR_REG + 1] == 0x00000010u,
         "ib regs loaded: INDEX_BUFFER is 0x%08x%08x, want 0x0000001000040000",
         eval.regs[IB_ADDR_REG + 1], eval.regs[IB_ADDR_REG]);
   CHECK(eval.regs[IB_SIZE_REG] == 600,
         "ib regs loaded: INDEX_BUFFER_SIZE is %u, want 600 (the placeholder 0 "
         "must be replaced)",
         eval.regs[IB_SIZE_REG]);
}

/* 地址为 0：两个寄存器是 PanVK 的空索引缓冲（0x1000、0），与直接绘制绑空视图的写法
 * 相同（panvk_vX_cmd_draw.c 的 CmdBindIndexBuffer2 写 0x1000 与 0）。 */
static void
test_ib_regs_zero(void)
{
   uint32_t cmd[4] = {0, 0, 600u, 57u};
   struct panvk_cs_eval eval;

   if (!ib_regs_run(cmd, 4, "ib regs zero", &eval))
      return;

   CHECK(eval.regs[IB_ADDR_REG] == (uint32_t)PANVK_ISTAT_EMPTY_IB_ADDR &&
            eval.regs[IB_ADDR_REG + 1] == 0,
         "ib regs zero: INDEX_BUFFER is 0x%08x%08x, want 0x0000000000001000",
         eval.regs[IB_ADDR_REG + 1], eval.regs[IB_ADDR_REG]);
   CHECK(eval.regs[IB_SIZE_REG] == 0,
         "ib regs zero: INDEX_BUFFER_SIZE is %u, want 0",
         eval.regs[IB_SIZE_REG]);
}

/* 参数块的用例：一个 32 字节的假参数块，地址字段在 8、元素数字段在 24。 */
struct ib_block_ctx {
   const struct panvk_istat_state *istat;
};

static void
emit_ib_block(struct cs_builder *b, void *ctx)
{
   const struct ib_block_ctx *c = ctx;

   panvk_istat_emit_ib_block(b, c->istat, IB_BLOCK_ADDR, IB_ADDR_OFFSET,
                             IB_COUNT_OFFSET, cs_reg64(b, IB_CMD_REG),
                             cs_reg64(b, IB_VAL_REG), cs_reg32(b, IB_DATA_REG),
                             cs_reg32(b, IB_TMP_REG));
}

/* 运行一遍参数补丁：命令与参数块都登记给求值器。 */
static bool
ib_block_run(uint32_t *cmd, uint32_t *block, uint32_t size_B, const char *name)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   const struct panvk_istat_state istat = {
      .active = true,
      .desc = &ib_desc,
      .cmd_addr = IB_CMD_ADDR,
      .ib_size_B = size_B,
   };
   struct ib_block_ctx ctx = {.istat = &istat};
   const unsigned count =
      build_ib_stream(instrs, NULL, false, emit_ib_block, &ctx);
   struct panvk_cs_eval eval;

   CHECK(count != 0, "%s: the patch produced an empty stream", name);
   if (count == 0)
      return false;

   panvk_cs_eval_init(&eval);
   if (!panvk_cs_eval_add_mem(&eval, IB_CMD_ADDR, cmd, 4 * sizeof(uint32_t)) ||
       !panvk_cs_eval_add_mem(&eval, IB_BLOCK_ADDR, block, IB_BLOCK_BYTES)) {
      CHECK(false, "%s: registering the test memory failed: %s", name,
            eval.error);
      return false;
   }

   return run_stream(&eval, instrs, count, name);
}

static void
ib_block_fill(uint32_t *block)
{
   for (unsigned w = 0; w < IB_BLOCK_WORDS; w++)
      block[w] = 0xa0000000u + w;
}

/* 整块参数与期望逐字相同。 */
static void
ib_block_check(const uint32_t *block, const uint32_t *want, const char *name)
{
   for (unsigned w = 0; w < IB_BLOCK_WORDS; w++) {
      if (block[w] != want[w]) {
         CHECK(false, "%s: word %u (byte %u) is 0x%08x, want 0x%08x", name, w,
               w * 4, block[w], want[w]);
         return;
      }
   }
}

static uint32_t *
ib_block_word(uint32_t *block, uint32_t byte)
{
   return &block[byte / 4];
}

/* 大小 600 按本遍的位宽换成元素数：16 位一遍 300、32 位一遍 150（600 / 2、600 / 4）。
 * 地址是命令里的地址，块里其余字不变。 */
static void
test_ib_block_loaded(void)
{
   static const struct {
      uint32_t size_B;
      uint32_t want_count;
      const char *name;
   } cases[] = {
      {2, 300, "ib block 16-bit"},
      {4, 150, "ib block 32-bit"},
   };
   uint32_t cmd[4] = {0x00040000u, 0x00000010u, 600u, 42u};

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      uint32_t block[IB_BLOCK_WORDS];
      uint32_t want[IB_BLOCK_WORDS];

      ib_block_fill(block);
      memcpy(want, block, sizeof(want));

      if (!ib_block_run(cmd, block, cases[c].size_B, cases[c].name))
         continue;

      CHECK(*ib_block_word(block, IB_ADDR_OFFSET) == 0x00040000u &&
               *ib_block_word(block, IB_ADDR_OFFSET + 4) == 0x00000010u,
            "%s: the address field is 0x%08x%08x, want 0x0000001000040000",
            cases[c].name, *ib_block_word(block, IB_ADDR_OFFSET + 4),
            *ib_block_word(block, IB_ADDR_OFFSET));
      CHECK(*ib_block_word(block, IB_COUNT_OFFSET) == cases[c].want_count,
            "%s: the element count is %u, want %u", cases[c].name,
            *ib_block_word(block, IB_COUNT_OFFSET), cases[c].want_count);

      *ib_block_word(want, IB_ADDR_OFFSET) = 0x00040000u;
      *ib_block_word(want, IB_ADDR_OFFSET + 4) = 0x00000010u;
      *ib_block_word(want, IB_COUNT_OFFSET) = cases[c].want_count;
      ib_block_check(block, want, cases[c].name);
   }
}

/* 地址为 0：地址字段写空索引缓冲的地址、元素数写 0，块里其余字不变。 */
static void
test_ib_block_zero(void)
{
   uint32_t cmd[4] = {0, 0, 600u, 42u};
   uint32_t block[IB_BLOCK_WORDS];
   uint32_t want[IB_BLOCK_WORDS];

   ib_block_fill(block);
   memcpy(want, block, sizeof(want));

   if (!ib_block_run(cmd, block, 2, "ib block zero"))
      return;

   CHECK(*ib_block_word(block, IB_ADDR_OFFSET) ==
               (uint32_t)PANVK_ISTAT_EMPTY_IB_ADDR &&
            *ib_block_word(block, IB_ADDR_OFFSET + 4) == 0,
         "ib block zero: the address field is 0x%08x%08x, want 0x000000000000"
         "1000", *ib_block_word(block, IB_ADDR_OFFSET + 4),
         *ib_block_word(block, IB_ADDR_OFFSET));
   CHECK(*ib_block_word(block, IB_COUNT_OFFSET) == 0,
         "ib block zero: the element count is %u, want 0",
         *ib_block_word(block, IB_COUNT_OFFSET));

   *ib_block_word(want, IB_ADDR_OFFSET) = (uint32_t)PANVK_ISTAT_EMPTY_IB_ADDR;
   *ib_block_word(want, IB_ADDR_OFFSET + 4) = 0;
   *ib_block_word(want, IB_COUNT_OFFSET) = 0;
   ib_block_check(block, want, "ib block zero");
}

/* 两遍：同一条命令录两遍（16 位与 32 位），每遍先写占位、补寄存器与自己的参数块，
 * 再用索引格式守卫包住"这一遍的作业"（这里用一次存储代替 RUN_IDVS：把这一遍参数块
 * 里的元素数抄到这一遍的槽）。两条命令的地址相同、大小 600：格式是 42 时只有 32 位
 * 那一遍执行、抄出 150；其余格式只有 16 位那一遍执行、抄出 300。这就是每条命令按
 * Format 录两遍、各遍的值来自这一遍补丁的效果。 */
#define IB_TWOPASS_OUT_ADDR 0x0000d000u

struct ib_twopass_ctx {
   const struct panvk_istat_state *istat;
};

static void
emit_ib_twopass(struct cs_builder *b, void *ctx)
{
   const struct ib_twopass_ctx *c = ctx;

   for (unsigned pass = 0; pass < PANVK_ISTAT_IB_PASS_COUNT; pass++) {
      const uint64_t block_addr = IB_BLOCK_ADDR + pass * IB_BLOCK_BYTES;
      const uint64_t out_addr = IB_TWOPASS_OUT_ADDR + pass * 4u;
      struct panvk_istat_state istat = *c->istat;
      const struct panvk_cond_render_state cond = {
         .guard = {
            .fmt = true,
            .fmt_addr = istat.cmd_addr + 12,
            .want32 = panvk_istat_ib_pass_32(pass),
         },
      };

      istat.ib_size_B = panvk_istat_ib_pass_size(pass);

      /* 占位：地址 0x1000、字节数 0（prepare_index_buffer 的两条 move），补丁把两个
       * 寄存器换成命令里的值。 */
      cs_move32_to(b, cs_reg32(b, IB_SIZE_REG), 0);
      cs_move64_to(b, cs_reg64(b, IB_ADDR_REG), PANVK_ISTAT_EMPTY_IB_ADDR);
      panvk_istat_emit_ib_regs(b, &istat, cs_reg64(b, IB_ADDR_REG),
                               cs_reg32(b, IB_SIZE_REG), cs_reg64(b, IB_CMD_REG),
                               cs_reg64(b, IB_VAL_REG), cs_reg32(b, IB_DATA_REG));

      /* 这一遍的内核参数块：地址与元素数按这一遍的位宽补。 */
      panvk_istat_emit_ib_block(b, &istat, block_addr, IB_ADDR_OFFSET,
                                IB_COUNT_OFFSET, cs_reg64(b, IB_CMD_REG),
                                cs_reg64(b, IB_VAL_REG), cs_reg32(b, IB_DATA_REG),
                                cs_reg32(b, IB_TMP_REG));

      /* 守卫包住这一遍的作业：把这一遍参数块里的元素数抄进这一遍的槽。 */
      panvk_cond_render_wrap(b, &cond, cs_reg32(b, VAL_REG),
                             cs_reg64(b, ADDR_REG), cs_reg64(b, INHERIT_REG),
                             INHERIT_FLAG_OFFSET) {
         struct cs_index addr = cs_reg64(b, 70);
         struct cs_index data = cs_reg32(b, 72);

         cs_move64_to(b, addr, block_addr + IB_COUNT_OFFSET);
         cs_load32_to(b, data, addr, 0);
         cs_move64_to(b, addr, out_addr);
         cs_store32(b, data, addr, 0);
      }
   }
}

static const uint32_t ib_twopass_untouched = 0xdeadbeefu;

static void
run_ib_twopass(uint32_t format, bool want_pass32, const char *name)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   uint32_t cmd[4] = {0x00040000u, 0x00000010u, 600u, format};
   uint32_t blocks[2 * IB_BLOCK_WORDS];
   uint32_t out[2] = {ib_twopass_untouched, ib_twopass_untouched};
   const struct panvk_istat_state istat = {
      .active = true,
      .desc = &ib_desc,
      .cmd_addr = IB_CMD_ADDR,
   };
   struct ib_twopass_ctx ctx = {.istat = &istat};
   const unsigned count =
      build_ib_stream(instrs, NULL, false, emit_ib_twopass, &ctx);
   struct panvk_cs_eval eval;

   CHECK(count != 0, "%s: the two passes produced an empty stream", name);
   if (count == 0)
      return;

   for (unsigned w = 0; w < ARRAY_SIZE(blocks); w++)
      blocks[w] = 0xa0000000u + w;

   panvk_cs_eval_init(&eval);
   if (!panvk_cs_eval_add_mem(&eval, IB_CMD_ADDR, cmd, sizeof(cmd)) ||
       !panvk_cs_eval_add_mem(&eval, IB_BLOCK_ADDR, blocks, sizeof(blocks)) ||
       !panvk_cs_eval_add_mem(&eval, IB_TWOPASS_OUT_ADDR, out, sizeof(out))) {
      CHECK(false, "%s: registering the test memory failed: %s", name,
            eval.error);
      return;
   }

   if (!run_stream(&eval, instrs, count, name))
      return;

   /* 两遍都补了各自的参数块：16 位一遍 300 个元素、32 位一遍 150 个（600 / 2、600 / 4）。 */
   CHECK(blocks[0 * IB_BLOCK_WORDS + IB_COUNT_OFFSET / 4] == 300,
         "%s: the 16-bit pass left the count %u, want 300", name,
         blocks[0 * IB_BLOCK_WORDS + IB_COUNT_OFFSET / 4]);
   CHECK(blocks[1 * IB_BLOCK_WORDS + IB_COUNT_OFFSET / 4] == 150,
         "%s: the 32-bit pass left the count %u, want 150", name,
         blocks[1 * IB_BLOCK_WORDS + IB_COUNT_OFFSET / 4]);

   /* 只有与格式相符的那一遍的作业执行。 */
   if (want_pass32) {
      CHECK(out[1] == 150, "%s: the 32-bit pass recorded %u, want 150", name,
            out[1]);
      CHECK(out[0] == ib_twopass_untouched,
            "%s: the 16-bit pass also recorded (%u)", name, out[0]);
   } else {
      CHECK(out[0] == 300, "%s: the 16-bit pass recorded %u, want 300", name,
            out[0]);
      CHECK(out[1] == ib_twopass_untouched,
            "%s: the 32-bit pass also recorded (%u)", name, out[1]);
   }

   /* 补过之后两个寄存器是命令里的值，不是占位。 */
   CHECK(eval.regs[IB_ADDR_REG] == 0x00040000u &&
            eval.regs[IB_ADDR_REG + 1] == 0x00000010u &&
            eval.regs[IB_SIZE_REG] == 600,
         "%s: the registers are 0x%08x%08x / %u, want 0x0000001000040000 / 600",
         name, eval.regs[IB_ADDR_REG + 1], eval.regs[IB_ADDR_REG],
         eval.regs[IB_SIZE_REG]);
}

static void
test_ib_two_passes(void)
{
   /* 42 = R32_UINT 走 32 位那一遍，57（R16_UINT）、0、41、0xFFFFFFFF 走 16 位那一遍。 */
   static const uint32_t formats[] = {42, 57, 0, 41, 0xffffffffu};
   static const bool pass32[5] = {true, false, false, false, false};

   for (unsigned f = 0; f < ARRAY_SIZE(formats); f++) {
      char name[64];

      snprintf(name, sizeof(name), "two passes, format=%u", formats[f]);
      run_ib_twopass(formats[f], pass32[f], name);
   }
}

/* 按值传给预编译内核的参数：登记两个字段的偏移，补丁把地址与元素数写进块里那两处，
 * 录过之后登记清掉。不带上下文的那一条用来核"清掉之后不再录"。 */
static void
emit_ib_precomp(struct cs_builder *b, void *ctx)
{
   struct panvk_istat_state *istat = ctx;

   panvk_istat_precomp_ib_begin(istat, IB_ADDR_OFFSET, IB_COUNT_OFFSET);
   panvk_istat_precomp_ib_emit(b, istat, IB_BLOCK_ADDR, cs_reg64(b, IB_CMD_REG),
                               cs_reg64(b, IB_VAL_REG), cs_reg32(b, IB_DATA_REG),
                               cs_reg32(b, IB_TMP_REG));
}

static void
emit_ib_precomp_only(struct cs_builder *b, void *ctx)
{
   struct panvk_istat_state *istat = ctx;

   panvk_istat_precomp_ib_emit(b, istat, IB_BLOCK_ADDR, cs_reg64(b, IB_CMD_REG),
                               cs_reg64(b, IB_VAL_REG), cs_reg32(b, IB_DATA_REG),
                               cs_reg32(b, IB_TMP_REG));
}

static void
test_ib_precomp(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   uint32_t cmd[4] = {0x00040000u, 0x00000010u, 600u, 57u};
   uint32_t block[IB_BLOCK_WORDS];
   uint32_t want[IB_BLOCK_WORDS];
   struct panvk_istat_state istat = {
      .active = true,
      .desc = &ib_desc,
      .cmd_addr = IB_CMD_ADDR,
      .ib_size_B = 2,
   };
   struct panvk_cs_eval eval;
   unsigned count;
   unsigned after;

   ib_block_fill(block);
   memcpy(want, block, sizeof(want));

   count = build_ib_stream(instrs, NULL, false, emit_ib_precomp, &istat);
   CHECK(count != 0, "precomp: the patch produced an empty stream");
   if (count == 0)
      return;

   CHECK(!istat.precomp_ib.valid,
         "precomp: the registration is still valid after the patch");

   panvk_cs_eval_init(&eval);
   if (!panvk_cs_eval_add_mem(&eval, IB_CMD_ADDR, cmd, sizeof(cmd)) ||
       !panvk_cs_eval_add_mem(&eval, IB_BLOCK_ADDR, block, sizeof(block))) {
      CHECK(false, "precomp: registering the test memory failed: %s",
            eval.error);
      return;
   }

   if (!run_stream(&eval, instrs, count, "precomp"))
      return;

   CHECK(*ib_block_word(block, IB_ADDR_OFFSET) == 0x00040000u &&
            *ib_block_word(block, IB_ADDR_OFFSET + 4) == 0x00000010u,
         "precomp: the address field is 0x%08x%08x, want 0x0000001000040000",
         *ib_block_word(block, IB_ADDR_OFFSET + 4),
         *ib_block_word(block, IB_ADDR_OFFSET));
   CHECK(*ib_block_word(block, IB_COUNT_OFFSET) == 300,
         "precomp: the element count is %u, want 300",
         *ib_block_word(block, IB_COUNT_OFFSET));

   *ib_block_word(want, IB_ADDR_OFFSET) = 0x00040000u;
   *ib_block_word(want, IB_ADDR_OFFSET + 4) = 0x00000010u;
   *ib_block_word(want, IB_COUNT_OFFSET) = 300;
   ib_block_check(block, want, "precomp");

   /* 登记已经清掉：再来一次不录任何指令。 */
   after = build_ib_stream(instrs, NULL, false, emit_ib_precomp_only, &istat);
   CHECK(after == 0, "precomp: %u instruction(s) after the registration was "
                     "cleared, want 0", after);
}

/* 状态不生效、或补丁表里没有索引缓冲项：三种补丁与登记都一条指令也不录。 */
static void
test_ib_patch_skipped(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   const struct panvk_istat_state inactive = {
      .active = false,
      .desc = &ib_desc,
      .cmd_addr = IB_CMD_ADDR,
      .ib_size_B = 2,
   };
   const struct panvk_istat_state no_ib = {
      .active = true,
      .desc = &vb_push_desc,
      .cmd_addr = IB_CMD_ADDR,
      .ib_size_B = 2,
   };
   const struct panvk_istat_state no_desc = {
      .active = true,
      .desc = NULL,
      .cmd_addr = IB_CMD_ADDR,
      .ib_size_B = 2,
   };
   const struct panvk_istat_state states[3] = {inactive, no_ib, no_desc};
   static const char *const names[3] = {"inactive", "no index buffer item",
                                        "no patch table"};

   for (unsigned s = 0; s < 3; s++) {
      struct ib_regs_ctx regs_ctx = {.istat = &states[s]};
      struct ib_block_ctx block_ctx = {.istat = &states[s]};
      struct panvk_istat_state istat = states[s];
      const unsigned regs =
         build_ib_stream(instrs, NULL, false, emit_ib_regs, &regs_ctx);
      const unsigned block =
         build_ib_stream(instrs, NULL, false, emit_ib_block, &block_ctx);
      const unsigned precomp =
         build_ib_stream(instrs, NULL, false, emit_ib_precomp, &istat);

      CHECK(regs == 0, "%s: the register patch recorded %u instruction(s), "
                       "want 0", names[s], regs);
      CHECK(block == 0, "%s: the block patch recorded %u instruction(s), want 0",
            names[s], block);
      CHECK(precomp == 0, "%s: the parameter patch recorded %u instruction(s), "
                          "want 0", names[s], precomp);
      CHECK(!istat.precomp_ib.valid,
            "%s: a registration was kept although nothing is patched", names[s]);
   }
}

/* 两遍的常数表与索引缓冲项的查询：位宽、图元重启、守卫要看的一侧、右移位数、命令
 * 内的源偏移。输入与期望值在运行期取自 volatile 变量（理由同上）。 */
static volatile uint32_t rt_ib_pass0 = 0;
static volatile uint32_t rt_ib_pass1 = 1;
static volatile uint32_t rt_ib_size16 = 2;
static volatile uint32_t rt_ib_size32 = 4;
static const struct panvk_d3d12_istat_desc *const rt_ib_descs[2] = {
   &ib_desc,
   &vb_push_desc,
};

static void
test_ib_pass_table(void)
{
   const uint32_t pass0 = rt_ib_pass0;
   const uint32_t pass1 = rt_ib_pass1;
   const uint32_t size16 = rt_ib_size16;
   const uint32_t size32 = rt_ib_size32;
   const struct panvk_d3d12_istat_desc *with_ib = rt_ib_descs[0];
   const struct panvk_d3d12_istat_desc *no_ib = rt_ib_descs[1];

   CHECK(PANVK_ISTAT_IB_PASS_COUNT == 2, "pass table: %u pass(es), want 2",
         PANVK_ISTAT_IB_PASS_COUNT);
   CHECK(panvk_istat_ib_pass_size(pass0) == size16,
         "pass table: pass %u has %u byte(s), want %u", pass0,
         panvk_istat_ib_pass_size(pass0), size16);
   CHECK(panvk_istat_ib_pass_size(pass1) == size32,
         "pass table: pass %u has %u byte(s), want %u", pass1,
         panvk_istat_ib_pass_size(pass1), size32);

   CHECK(panvk_istat_ib_pass_restart(with_ib, pass0),
         "pass table: the 16-bit pass does not restart, the signature says it "
         "does");
   CHECK(!panvk_istat_ib_pass_restart(with_ib, pass1),
         "pass table: the 32-bit pass restarts, the signature says it does not");

   CHECK(!panvk_istat_ib_pass_32(pass0),
         "pass table: pass %u is the 32-bit one", pass0);
   CHECK(panvk_istat_ib_pass_32(pass1), "pass table: pass %u is not the 32-bit "
                                       "one", pass1);

   CHECK(panvk_istat_ib_shift(size16) == 1 && panvk_istat_ib_shift(size32) == 2,
         "pass table: the shift of %u / %u byte(s) is %u / %u, want 1 / 2",
         size16, size32, panvk_istat_ib_shift(size16),
         panvk_istat_ib_shift(size32));

   CHECK(panvk_istat_ib_op_src(with_ib) == 0,
         "pass table: the index buffer source offset is %d, want 0",
         panvk_istat_ib_op_src(with_ib));
   CHECK(panvk_istat_ib_op_src(no_ib) < 0,
         "pass table: a table without an index buffer item has source offset %d",
         panvk_istat_ib_op_src(no_ib));
}

/* ---- 起始实例修正 ---- */

/* 下面两组用例的输入与期望值都经 volatile 变量取得。被调的帮助函数是 static inline
 * 的纯函数，输入若全是编译期常量，标准 /O2 的构件会把整段用例折掉：用例名、失败
 * 分支与消息都不留在构件里，运行期也不执行这些断言。volatile 读到的值编译器不能当
 * 作常量，断言因而在 /O2 下真的执行。数值按命令基址、偏移与起始实例 × 步长的算式
 * 给出。 */
static volatile uint32_t rt_instance_slot = 2;
static volatile uint32_t rt_instance_other_slot = 3;
static volatile uint32_t rt_instance_per_instance = 1;
static volatile uint32_t rt_instance_per_vertex = 0;
/* 一条命令的顶点输入：位置号 0～3 落在槽 0、2、2、2，位置号 1、3 按实例取值。 */
static volatile uint32_t rt_instance_binding[4] = {0, 2, 2, 2};
static volatile uint32_t rt_instance_attribute_per_instance[4] = {0, 1, 0, 1};
/* 补丁表只改写槽 2，掩码应当只有位置号 1 与 3：位置号 0 在别的槽上，位置号 2 虽然
 * 在改写的槽上但按顶点取值。 */
static volatile uint32_t rt_instance_want_mask =
   BITFIELD_BIT(1) | BITFIELD_BIT(3);
static volatile uint32_t rt_instance_zero_mask = 0;
static volatile uint32_t rt_instance_indexed = 1;
static volatile uint32_t rt_instance_not_indexed = 0;
static volatile uint32_t rt_instance_want_indexed = 1;
static volatile uint32_t rt_instance_want_not_indexed = 0;
/* 绘制参数地址取命令基址 0x0000001000020000 加偏移 8（0x0000001000020008），驱动集
 * 地址另取一个值以便分辨。 */
static volatile uint64_t rt_instance_driver_set = 0x0000002000050000ull;
static volatile uint64_t rt_instance_draw_params = 0x0000001000020008ull;
/* 不派发时参数应保持的位型：memset 的填充值不是全零，被改写就能分辨。 */
static volatile uint64_t rt_instance_untouched = 0x5a5a5a5a5a5a5a5aull;
/* 状态的 active 与补丁表指针也在运行期取得：二者若是编译期常量，"补丁表里没有顶点
 * 缓冲项"与"状态不生效"两种情形的返回值在编译期就能判定，对应的断言仍会被折掉。 */
static volatile uint32_t rt_instance_active = 1;
static volatile uint32_t rt_instance_inactive = 0;
static volatile uint32_t rt_instance_vb_desc = 0;
static volatile uint32_t rt_instance_push_desc = 1;
static const struct panvk_d3d12_istat_desc *const rt_instance_descs[2] = {
   &vb_slot2_desc,
   &vb_push_desc,
};

/* 只有被签名改写的槽上的逐实例属性要加起始实例的偏移：按顶点取值的不加，别的槽
 * 不加，状态不生效或补丁表里没有顶点缓冲项时一个也不加。 */
static void
test_instance_attrib(void)
{
   const struct panvk_istat_state with_vb = {
      .active = rt_instance_active != 0,
      .desc = rt_instance_descs[rt_instance_vb_desc],
      .cmd_addr = VB_CMD_ADDR,
   };
   const struct panvk_istat_state no_vb = {
      .active = rt_instance_active != 0,
      .desc = rt_instance_descs[rt_instance_push_desc],
      .cmd_addr = VB_CMD_ADDR,
   };
   const struct panvk_istat_state inactive = {
      .active = rt_instance_inactive != 0,
      .desc = rt_instance_descs[rt_instance_vb_desc],
      .cmd_addr = VB_CMD_ADDR,
   };
   const uint32_t slot = rt_instance_slot;
   const uint32_t other_slot = rt_instance_other_slot;
   const bool per_instance = rt_instance_per_instance != 0;
   const bool per_vertex = rt_instance_per_vertex != 0;

   CHECK(panvk_istat_instance_attrib(&with_vb, slot, per_instance),
         "instance attrib: slot %u is rewritten and the attribute is per "
         "instance", slot);
   CHECK(!panvk_istat_instance_attrib(&with_vb, slot, per_vertex),
         "instance attrib: a per-vertex attribute on slot %u must not be "
         "changed", slot);
   CHECK(!panvk_istat_instance_attrib(&with_vb, other_slot, per_instance),
         "instance attrib: slot %u is not rewritten", other_slot);
   CHECK(!panvk_istat_instance_attrib(&no_vb, slot, per_instance),
         "instance attrib: the patch table has no vertex buffer item");
   CHECK(!panvk_istat_instance_attrib(&inactive, slot, per_instance),
         "instance attrib: the indirect state is not active");
}

/* 派发参数：掩码按顶点输入逐位算出来，四个字段按调用处给的值填，不带索引时
 * indexed 是 0；状态不生效、补丁表里没有顶点缓冲项或掩码为 0 时不派发，参数原样
 * 不动。 */
static void
test_instance_args(void)
{
   const struct panvk_istat_state with_vb = {
      .active = rt_instance_active != 0,
      .desc = rt_instance_descs[rt_instance_vb_desc],
      .cmd_addr = VB_CMD_ADDR,
   };
   const struct panvk_istat_state no_vb = {
      .active = rt_instance_active != 0,
      .desc = rt_instance_descs[rt_instance_push_desc],
      .cmd_addr = VB_CMD_ADDR,
   };
   const struct panvk_istat_state inactive = {
      .active = rt_instance_inactive != 0,
      .desc = rt_instance_descs[rt_instance_vb_desc],
      .cmd_addr = VB_CMD_ADDR,
   };
   /* 顶点输入与期望值都在运行期从 volatile 变量抄来，理由见上面那组变量的注释。 */
   uint32_t attribute_binding[4];
   bool attribute_per_instance[4];
   const uint64_t driver_set = rt_instance_driver_set;
   const uint64_t draw_params = rt_instance_draw_params;
   const uint64_t untouched = rt_instance_untouched;
   const uint32_t want_mask = rt_instance_want_mask;
   const uint32_t zero_mask = rt_instance_zero_mask;
   const bool indexed = rt_instance_indexed != 0;
   const bool not_indexed = rt_instance_not_indexed != 0;
   const uint32_t want_indexed = rt_instance_want_indexed;
   const uint32_t want_not_indexed = rt_instance_want_not_indexed;
   uint32_t mask = 0;
   struct panvk_istat_instance_args args;

   for (unsigned i = 0; i < ARRAY_SIZE(attribute_binding); i++) {
      attribute_binding[i] = rt_instance_binding[i];
      attribute_per_instance[i] = rt_instance_attribute_per_instance[i] != 0;
   }

   for (unsigned i = 0; i < ARRAY_SIZE(attribute_binding); i++) {
      if (panvk_istat_instance_attrib(&with_vb, attribute_binding[i],
                                      attribute_per_instance[i]))
         mask |= BITFIELD_BIT(i);
   }

   CHECK(mask == want_mask,
         "instance args: the attribute mask is 0x%08x, want only the "
         "per-instance attributes on slot 2 (0x%08x)", mask, want_mask);

   /* 参数结构与 pregen 生成的那一份同布局：四项、24 字节、没有填充。两份的大小由
    * 派发处的编译期断言核对。 */
   CHECK(sizeof(args) == 24, "instance args: %u byte(s), want 24",
         (unsigned)sizeof(args));
   CHECK(offsetof(struct panvk_istat_instance_args, driver_set) == 0 &&
            offsetof(struct panvk_istat_instance_args, draw_params) == 8 &&
            offsetof(struct panvk_istat_instance_args, attrib_mask) == 16 &&
            offsetof(struct panvk_istat_instance_args, indexed) == 20,
         "instance args: the fields are not at 0, 8, 16, 20");

   memset(&args, 0x5a, sizeof(args));
   CHECK(panvk_istat_instance_args(&with_vb, driver_set, draw_params, mask,
                                   indexed, &args),
         "instance args: the dispatch is missing although all three conditions "
         "hold");
   CHECK(args.driver_set == driver_set,
         "instance args: the driver set is 0x%016" PRIx64 ", want 0x%016" PRIx64,
         args.driver_set, driver_set);
   CHECK(args.draw_params == draw_params,
         "instance args: the draw parameters are 0x%016" PRIx64
         ", want 0x%016" PRIx64, args.draw_params, draw_params);
   CHECK(args.attrib_mask == mask,
         "instance args: the attribute mask is 0x%08x, want 0x%08x",
         args.attrib_mask, mask);
   CHECK(args.indexed == want_indexed,
         "instance args: indexed is %u, want %u (the draw has an index buffer)",
         args.indexed, want_indexed);

   memset(&args, 0x5a, sizeof(args));
   CHECK(panvk_istat_instance_args(&with_vb, driver_set, draw_params, mask,
                                   not_indexed, &args),
         "instance args: the dispatch is missing without an index buffer");
   CHECK(args.indexed == want_not_indexed,
         "instance args: indexed is %u, want %u (the draw has no index buffer)",
         args.indexed, want_not_indexed);

   memset(&args, 0x5a, sizeof(args));
   CHECK(!panvk_istat_instance_args(&inactive, driver_set, draw_params, mask,
                                    indexed, &args),
         "instance args: the state is not active, the dispatch must be skipped");
   CHECK(!panvk_istat_instance_args(&no_vb, driver_set, draw_params, mask,
                                    indexed, &args),
         "instance args: the patch table has no vertex buffer item, the "
         "dispatch must be skipped");
   CHECK(!panvk_istat_instance_args(&with_vb, driver_set, draw_params,
                                    zero_mask, indexed, &args),
         "instance args: a zero mask has no per-instance attribute, the "
         "dispatch must be skipped");
   CHECK(args.driver_set == untouched && args.draw_params == untouched &&
            args.attrib_mask == (uint32_t)untouched &&
            args.indexed == (uint32_t)untouched,
         "instance args: the parameters changed although nothing is dispatched");
}

/* ---- 开发板的两组签名 ---- */

/* 探针 istat_vb 与 istat_instance 的签名与参数（开发板实测的建立行：字节步长 48、
 * 三条命令、槽 0 的步长 12、20、0 与槽 1 地址为 0；字节步长 32、两条命令、槽 1
 * 的步长 8 与 16；驱动日志的改写槽掩码 0x3 与 0x2）。顶点输入取探针的输入布局：
 * 位置号 0 是 POSITION，在槽 0、逐顶点；位置号 1 是 OFFSET，在槽 1、逐实例、除数
 * 1。缓冲地址是开发板日志里没有的值，取互不相同的假地址；字节数按探针上传的数组
 * 大小（24 个顶点 × 12 字节 = 288，24 × 20 = 480，逐实例偏移 4 × 8 = 32 与
 * 4 × 16 = 64）。 */
#define BOARD_VB_DENSE_ADDR 0x0000001000100000ull
#define BOARD_VB_PAD_ADDR 0x0000001000200000ull
#define BOARD_INST8_ADDR 0x0000001000300000ull
#define BOARD_INST16_ADDR 0x0000001000400000ull

static const struct panvk_d3d12_istat_op board_vb_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_VB, .src_offset = 0, .dst = 0},
   {.kind = PANVK_D3D12_ISTAT_VB, .src_offset = 16, .dst = 1},
};

static const struct panvk_d3d12_istat_desc board_vb_desc = {
   .op_count = ARRAY_SIZE(board_vb_ops),
   .ops = board_vb_ops,
   .zero_vb_size = VB_ZERO_SIZE,
};

static const struct panvk_d3d12_istat_op board_instance_ops[] = {
   {.kind = PANVK_D3D12_ISTAT_VB, .src_offset = 0, .dst = 1},
};

static const struct panvk_d3d12_istat_desc board_instance_desc = {
   .op_count = ARRAY_SIZE(board_instance_ops),
   .ops = board_instance_ops,
   .zero_vb_size = VB_ZERO_SIZE,
};

/* 一条顶点缓冲视图写进命令内存：地址低半、高半、字节数、步长。 */
static void
board_put_vbv(uint32_t *words, uint64_t addr, uint32_t size, uint32_t stride)
{
   words[0] = (uint32_t)addr;
   words[1] = (uint32_t)(addr >> 32);
   words[2] = size;
   words[3] = stride;
}

/* 一条绘制参数写进命令内存：VertexCountPerInstance、InstanceCount、
 * StartVertexLocation、StartInstanceLocation。 */
static void
board_put_draw(uint32_t *words, uint32_t vertices, uint32_t instances,
               uint32_t first_vertex, uint32_t first_instance)
{
   words[0] = vertices;
   words[1] = instances;
   words[2] = first_vertex;
   words[3] = first_instance;
}

/* istat_vb：三条命令各补自己的一份驱动集。第 0、1 条两槽都有地址，槽 0 的步长 12
 * 与 20、槽 1 的步长 8；第 2 条槽 1 的地址为 0，槽 1 写全零缓冲、位置号 1 换取零
 * 格式、偏移与步长 0。补丁表里两个槽都有项，位置号 0 与 1 都在补丁里。 */
static void
test_vb_patch_board_vb(void)
{
   uint32_t cmds[3 * 12];
   const uint32_t zero_word0 = vb_zero_attrib_word0();
   const struct panvk_istat_vb_patch patch = {
      .attrib_mask = BITFIELD_BIT(0) | BITFIELD_BIT(1),
      .attrib_slot = {[0] = 0, [1] = 1},
      .attrib_zero_word0 = {[0] = zero_word0, [1] = zero_word0},
   };
   const uint32_t vb_offset = VB_OFFSET(0);
   const uint32_t slot0_byte = VB_BUFFER_BYTE(vb_offset, 0);
   const uint32_t slot1_byte = VB_BUFFER_BYTE(vb_offset, 1);
   const uint64_t want_addr0[3] = {BOARD_VB_DENSE_ADDR, BOARD_VB_PAD_ADDR,
                                   BOARD_VB_DENSE_ADDR};
   const uint32_t want_size0[3] = {288, 480, 288};
   const uint32_t want_stride0[3] = {12, 20, 12};

   memset(cmds, 0, sizeof(cmds));
   board_put_vbv(&cmds[0], BOARD_VB_DENSE_ADDR, 288, 12);
   board_put_vbv(&cmds[4], BOARD_INST8_ADDR, 32, 8);
   board_put_draw(&cmds[8], 6, 1, 0, 0);
   board_put_vbv(&cmds[12], BOARD_VB_PAD_ADDR, 480, 20);
   board_put_vbv(&cmds[16], BOARD_INST8_ADDR, 32, 8);
   board_put_draw(&cmds[20], 6, 1, 6, 0);
   board_put_vbv(&cmds[24], BOARD_VB_DENSE_ADDR, 288, 12);
   board_put_vbv(&cmds[28], 0, 0, 0);
   board_put_draw(&cmds[32], 6, 1, 12, 0);

   for (unsigned c = 0; c < 3; c++) {
      uint32_t set[VB_SET_WORDS];
      uint32_t want[VB_SET_WORDS];
      char name[32];
      const struct panvk_istat_state istat = {
         .active = true,
         .desc = &board_vb_desc,
         .cmd_addr = VB_CMD_ADDR + 48u * c,
         .index = c,
      };

      snprintf(name, sizeof(name), "board vb command %u", c);
      vb_set_fill(set);
      memcpy(want, set, sizeof(want));

      if (!vb_patch_run(&istat, &patch, vb_offset, cmds, sizeof(cmds), set,
                        name))
         return;

      vb_set_put32(want, slot0_byte + VB_SIZE_OFFSET, want_size0[c]);
      vb_set_put64(want, slot0_byte + VB_ADDRESS_OFFSET, want_addr0[c]);
      vb_set_put32(want, VB_ATTRIB_BYTE(0) + VB_ATTRIB_STRIDE_OFFSET,
                   want_stride0[c]);

      if (c < 2) {
         vb_set_put32(want, slot1_byte + VB_SIZE_OFFSET, 32);
         vb_set_put64(want, slot1_byte + VB_ADDRESS_OFFSET, BOARD_INST8_ADDR);
         vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET, 8);
      } else {
         vb_set_put32(want, slot1_byte + VB_SIZE_OFFSET, VB_ZERO_SIZE);
         vb_set_put64(want, slot1_byte + VB_ADDRESS_OFFSET, VB_ZERO_ADDR);
         vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_WORD0_OFFSET,
                      zero_word0);
         vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_OFFSET_OFFSET, 0);
         vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET, 0);
      }

      CHECK(vb_set_get32(set, VB_ATTRIB_BYTE(0) + VB_ATTRIB_STRIDE_OFFSET) ==
               want_stride0[c],
            "%s: attribute 0 Stride is %u, want %u", name,
            vb_set_get32(set, VB_ATTRIB_BYTE(0) + VB_ATTRIB_STRIDE_OFFSET),
            want_stride0[c]);
      vb_set_check(set, want, name);
   }
}

/* istat_instance：两条命令只改槽 1，步长 8 与 16，起始实例 1 与 2。补丁之后驱动集
 * 里位置号 1 的 Offset 不变、Stride 是命令里的值，位置号 0（槽 0）不动；起始实例
 * 修正内核的参数指向本条命令的绘制参数（命令起点加 16），从那里取到的起始实例是
 * 1 与 2。内核的算式由探针在开发板判定。 */
static void
test_vb_patch_board_instance(void)
{
   uint32_t cmds[2 * 8];
   const struct panvk_istat_vb_patch patch = {
      .attrib_mask = BITFIELD_BIT(1),
      .attrib_slot = {[1] = 1},
      .attrib_zero_word0 = {[1] = vb_zero_attrib_word0()},
   };
   const uint32_t vb_offset = VB_OFFSET(0);
   const uint32_t slot1_byte = VB_BUFFER_BYTE(vb_offset, 1);
   const uint64_t want_addr[2] = {BOARD_INST8_ADDR, BOARD_INST16_ADDR};
   const uint32_t want_size[2] = {32, 64};
   const uint32_t want_stride[2] = {8, 16};
   const uint32_t want_first_instance[2] = {1, 2};

   board_put_vbv(&cmds[0], BOARD_INST8_ADDR, 32, 8);
   board_put_draw(&cmds[4], 6, 2, 0, 1);
   board_put_vbv(&cmds[8], BOARD_INST16_ADDR, 64, 16);
   board_put_draw(&cmds[12], 6, 2, 6, 2);

   for (unsigned c = 0; c < 2; c++) {
      uint32_t set[VB_SET_WORDS];
      uint32_t want[VB_SET_WORDS];
      char name[40];
      struct panvk_istat_instance_args args;
      const uint64_t cmd_addr = VB_CMD_ADDR + 32u * c;
      const struct panvk_istat_state istat = {
         .active = true,
         .desc = &board_instance_desc,
         .cmd_addr = cmd_addr,
         .index = c,
      };

      snprintf(name, sizeof(name), "board instance command %u", c);
      vb_set_fill(set);
      memcpy(want, set, sizeof(want));

      if (!vb_patch_run(&istat, &patch, vb_offset, cmds, sizeof(cmds), set,
                        name))
         return;

      vb_set_put32(want, slot1_byte + VB_SIZE_OFFSET, want_size[c]);
      vb_set_put64(want, slot1_byte + VB_ADDRESS_OFFSET, want_addr[c]);
      vb_set_put32(want, VB_ATTRIB_BYTE(1) + VB_ATTRIB_STRIDE_OFFSET,
                   want_stride[c]);
      vb_set_check(set, want, name);

      /* 位置号 1 在被改写的槽上、逐实例：派发，掩码只有位 1。 */
      const uint32_t mask =
         (panvk_istat_instance_attrib(&istat, 0, false) ? BITFIELD_BIT(0) : 0) |
         (panvk_istat_instance_attrib(&istat, 1, true) ? BITFIELD_BIT(1) : 0);

      CHECK(mask == BITFIELD_BIT(1), "%s: the attribute mask is 0x%08x, want "
                                     "0x00000002", name, mask);
      CHECK(panvk_istat_instance_args(&istat, VB_SET_ADDR, cmd_addr + 16, mask,
                                      false, &args),
            "%s: the start instance fix-up is not dispatched", name);

      const uint32_t draw_word = (uint32_t)(args.draw_params - VB_CMD_ADDR) / 4u;

      CHECK(cmds[draw_word + 3] == want_first_instance[c],
            "%s: the kernel reads start instance %u, want %u", name,
            cmds[draw_word + 3], want_first_instance[c]);
   }
}

/* 沿用驱动集的区间：生效的状态进入后为真，离开后为假；不生效的状态不进入；每条
 * 命令开始时整份状态重设，初值为假。 */
static void
test_keep_vs_driver_set(void)
{
   struct panvk_istat_state active = {
      .active = true,
      .desc = &board_instance_desc,
      .cmd_addr = VB_CMD_ADDR,
   };
   struct panvk_istat_state inactive = {
      .active = false,
      .desc = &board_instance_desc,
      .cmd_addr = VB_CMD_ADDR,
   };

   CHECK(!panvk_istat_vs_driver_set_kept(&active),
         "keep driver set: a new command state keeps the set");

   panvk_istat_keep_vs_driver_set_begin(&active);
   CHECK(panvk_istat_vs_driver_set_kept(&active),
         "keep driver set: the set is repacked inside the rewrite");

   panvk_istat_keep_vs_driver_set_end(&active);
   CHECK(!panvk_istat_vs_driver_set_kept(&active),
         "keep driver set: the set is still kept after the rewrite");

   panvk_istat_keep_vs_driver_set_begin(&inactive);
   CHECK(!panvk_istat_vs_driver_set_kept(&inactive),
         "keep driver set: an inactive state keeps the set");
   panvk_istat_keep_vs_driver_set_end(&inactive);
}

int
main(void)
{
   test_evaluator();
   fflush(stdout);
   test_count_guard();
   fflush(stdout);
   test_format_guard();
   fflush(stdout);
   test_combined();
   fflush(stdout);
   test_disabled();
   fflush(stdout);
   test_push_offset();
   fflush(stdout);
   test_push_patch();
   fflush(stdout);
   test_push_patch_skipped();
   fflush(stdout);
   test_push_patch_targets();
   fflush(stdout);
   test_push_incrementing();
   fflush(stdout);
   test_vb_patch_loaded();
   fflush(stdout);
   test_vb_patch_zero();
   fflush(stdout);
   test_vb_patch_two_slots();
   fflush(stdout);
   test_vb_patch_skipped();
   fflush(stdout);
   test_ib_shift();
   fflush(stdout);
   test_ib_regs_loaded();
   fflush(stdout);
   test_ib_regs_zero();
   fflush(stdout);
   test_ib_block_loaded();
   fflush(stdout);
   test_ib_block_zero();
   fflush(stdout);
   test_ib_two_passes();
   fflush(stdout);
   test_ib_precomp();
   fflush(stdout);
   test_ib_patch_skipped();
   fflush(stdout);
   test_ib_pass_table();
   fflush(stdout);
   test_instance_attrib();
   fflush(stdout);
   test_instance_args();
   fflush(stdout);
   test_vb_patch_board_vb();
   fflush(stdout);
   test_vb_patch_board_instance();
   fflush(stdout);
   test_keep_vs_driver_set();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
