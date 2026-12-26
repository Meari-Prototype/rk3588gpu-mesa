/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PresentKitCs_test.cpp --
 *    交帧拷贝程序模板流（pan_present_kit_cs.h）的 PC 单测。按开发板上
 *    的取值建三段模板流，逐条解码，核三件事：
 *      1. 结尾把拷出的像素写回内存：RUN_COMPUTE → 等端点槽 2 → MOVE32 flush_id
 *         = 0 → FLUSH_CACHE2（L2 与 LS 缓存都 CLEAN、无条件、在装载槽 0 上发
 *         信号）→ 等槽 0，之后没有别的指令。缺了这一段，内核报完成时像素还在
 *         GPU 缓存里，开发板只交一帧时屏上落后一帧。
 *      2. 内核保留的寄存器（本板 92～95）只读不写：参数块指针从 92:93 读，所有
 *         写寄存器的指令目的都在 92 以下。
 *      3. 指令只有这一段用到的几种，没有 CALL / JUMP（内核的 CALL 嵌套最多两层）；
 *         长度是 8 的倍数、不超过契约上限 4096 字节；三段只差 SPD_0 / TSD_0。
 *
 *    开发板取值：
 *      CSIF：regs 96、unpreserved 4，参数指针在 92:93（开发板实测）；
 *      拷贝程序：va=0x1ee000、code=1024/1152/3328 B、模板流在 0x1ef700 起，
 *        登记 group=64（开发板实测）。
 *        三段代码按 64 字节对齐排完是 0x1580，之后六个描述符各占 64 字节、
 *        正好排到 0x1700，所以 SPD_0 = 0x1ef580 + 64 × 变体号、TSD_0 =
 *        0x1ef640 + 64 × 变体号 [推断]。
 *      WG_SIZE 打包字按 group=64 打；合并工作组位取自编译结果，日志里没有，取 0。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Present_test.cpp）。
 * 文档：D3D-PRES-BLT
 */

#define PAN_ARCH 10
#include "genxml/gen_macros.h"
#include "genxml/cs_builder.h"
#include "present_kit/pan_present_kit_cs.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* CSF 指令的操作码与字段位置（genxml/v10.xml 的 "CS Opcode" 与各指令 struct）。 */
enum {
   OP_MOVE48 = 1,
   OP_MOVE32 = 2,
   OP_WAIT = 3,
   OP_RUN_COMPUTE = 4,
   OP_ADD_IMM32 = 16,
   OP_LOAD_MULTIPLE = 20,
   OP_SET_SB_ENTRY = 23,
   OP_CALL = 32,
   OP_JUMP = 33,
   OP_FLUSH_CACHE2 = 36,
};

static unsigned
op_of(uint64_t i)
{
   return (unsigned)(i >> 56);
}

static unsigned
dst_of(uint64_t i)
{
   return (unsigned)((i >> 48) & 0xffu);
}

/* WAIT 与 FLUSH_CACHE2 的等待掩码都在 16 位起。 */
static unsigned
wait_mask_of(uint64_t i)
{
   return (unsigned)((i >> 16) & 0xffffu);
}

#define BOARD_REGS        96u
#define BOARD_PARAM_REG   92u
#define BOARD_FAU_WORDS   8u        /* 参数块 64 字节 = 8 个 64 位字 */
#define BOARD_SPD0        0x1ef580ull
#define BOARD_TSD0        0x1ef640ull
#define TEMPLATE_MAX      4096u     /* RKG_PRESENT_BLT_TEMPLATE_MAX（driver/rk3588gpu_uapi.h） */
#define CAPACITY          64u       /* 同 pan_present_kit.h 的 PAN_PRESENT_KIT_TPL_INSTRS_MAX */

/* 建一段并逐条核；回字节数（0 = 没建成）。 */
static uint32_t
check_variant(unsigned v, uint32_t wg_word, uint64_t *instrs)
{
   struct PresentKitCsArgs a;
   uint32_t size;
   unsigned n, run = ~0u, flushes = 0, i;

   memset(&a, 0, sizeof(a));
   a.nr_regs = BOARD_REGS;
   a.param_reg = BOARD_PARAM_REG;
   a.spd_va = BOARD_SPD0 + 64u * v;
   a.tsd_va = BOARD_TSD0 + 64u * v;
   a.wg_size_word = wg_word;
   a.fau_words = BOARD_FAU_WORDS;

   size = PresentKitCsBuild(&a, instrs, CAPACITY);
   CHECK(size != 0u);
   CHECK(size % 8u == 0u);
   CHECK(size <= TEMPLATE_MAX);
   if (size == 0u || size % 8u != 0u)
      return size;
   n = size / 8u;

   for (i = 0; i < n; i++) {
      const uint64_t x = instrs[i];
      const unsigned op = op_of(x);

      /* 3. 只用到这几种指令，没有 CALL / JUMP。 */
      CHECK(op == OP_SET_SB_ENTRY || op == OP_LOAD_MULTIPLE || op == OP_WAIT ||
            op == OP_ADD_IMM32 || op == OP_MOVE48 || op == OP_MOVE32 ||
            op == OP_RUN_COMPUTE || op == OP_FLUSH_CACHE2);
      CHECK(op != OP_CALL && op != OP_JUMP);

      /* 2. 写寄存器的指令目的都在内核保留区之下（64 位的占两个）。 */
      if (op == OP_MOVE32 || op == OP_ADD_IMM32)
         CHECK(dst_of(x) < BOARD_PARAM_REG);
      if (op == OP_MOVE48)
         CHECK(dst_of(x) + 1u < BOARD_PARAM_REG);
      if (op == OP_LOAD_MULTIPLE) {
         /* 三个字载入 JOB_SIZE_X/Y/Z（37～39），地址取参数指针 92:93、偏移 32。 */
         CHECK(dst_of(x) == (unsigned)MALI_COMPUTE_SR_JOB_SIZE_X);
         CHECK(((x >> 40) & 0xffu) == BOARD_PARAM_REG);
         CHECK((x & 0xffffu) == 32u);
         CHECK(((x >> 16) & 0xffffu) == 0x7u);
      }
      if (op == OP_ADD_IMM32) {
         const unsigned src = (unsigned)((x >> 40) & 0xffu);
         CHECK(src == BOARD_PARAM_REG || src == BOARD_PARAM_REG + 1u);
         if (src == BOARD_PARAM_REG + 1u)
            CHECK((uint32_t)(x & 0xffffffffu) == (BOARD_FAU_WORDS << 24));
      }
      if (op == OP_MOVE48 && dst_of(x) == (unsigned)MALI_COMPUTE_SR_SPD_0)
         CHECK((x & 0xffffffffffffull) == a.spd_va);
      if (op == OP_MOVE48 && dst_of(x) == (unsigned)MALI_COMPUTE_SR_TSD_0)
         CHECK((x & 0xffffffffffffull) == a.tsd_va);
      if (op == OP_MOVE32 && dst_of(x) == (unsigned)MALI_COMPUTE_SR_WG_SIZE)
         CHECK((uint32_t)(x & 0xffffffffu) == wg_word);
      if (op == OP_RUN_COMPUTE) {
         CHECK(run == ~0u);      /* 只起一次计算 */
         run = i;
      }
      if (op == OP_FLUSH_CACHE2)
         flushes++;
   }

   /* 1. 结尾五条：RUN_COMPUTE、等端点、flush_id = 0、写回、等写回。 */
   CHECK(flushes == 1u);
   CHECK(run != ~0u && run + 5u == n);
   if (run == ~0u || run + 5u != n)
      return size;
   {
      const uint64_t wait_ep = instrs[run + 1];
      const uint64_t mov = instrs[run + 2];
      const uint64_t fl = instrs[run + 3];
      const uint64_t wait_ls = instrs[run + 4];
      const unsigned flush_reg = (unsigned)MALI_COMPUTE_SR_JOB_SIZE_X;

      CHECK(op_of(wait_ep) == OP_WAIT && wait_mask_of(wait_ep) == (1u << PRESENT_KIT_EP_SB));
      CHECK(op_of(mov) == OP_MOVE32 && dst_of(mov) == flush_reg && (mov & 0xffffffffu) == 0u);
      CHECK(op_of(fl) == OP_FLUSH_CACHE2);
      CHECK((fl & 0xfu) == (uint64_t)MALI_CS_FLUSH_MODE_CLEAN);          /* L2 */
      CHECK(((fl >> 4) & 0xfu) == (uint64_t)MALI_CS_FLUSH_MODE_CLEAN);   /* LS 缓存 */
      CHECK(((fl >> 8) & 0xfu) == (uint64_t)MALI_CS_OTHER_FLUSH_MODE_NONE);
      CHECK(wait_mask_of(fl) == 0u);
      CHECK(((fl >> 40) & 0xffu) == flush_reg);                          /* flush_id 寄存器 */
      CHECK(((fl >> 48) & 0xfu) == PRESENT_KIT_LS_SB);                   /* 信号槽 */
      CHECK(op_of(wait_ls) == OP_WAIT && wait_mask_of(wait_ls) == (1u << PRESENT_KIT_LS_SB));
   }
   return size;
}

int
main(void)
{
   uint64_t instrs[3][CAPACITY];
   uint32_t sizes[3];
   struct mali_compute_size_workgroup_packed wg;
   unsigned v, i;

   memset(&wg, 0, sizeof(wg));
   pan_pack(&wg, COMPUTE_SIZE_WORKGROUP, cfg) {
      cfg.workgroup_size_x = 64;
      cfg.workgroup_size_y = 1;
      cfg.workgroup_size_z = 1;
      cfg.allow_merging_workgroups = false;
   }

   for (v = 0; v < 3; v++)
      sizes[v] = check_variant(v, wg.opaque[0], instrs[v]);

   /* 三段长度相同，逐条只差 SPD_0 / TSD_0 两条 MOVE48。 */
   CHECK(sizes[0] == sizes[1] && sizes[1] == sizes[2]);
   if (sizes[0] != 0u && sizes[0] == sizes[1] && sizes[1] == sizes[2]) {
      for (v = 1; v < 3; v++) {
         unsigned diff = 0;

         for (i = 0; i < sizes[0] / 8u; i++) {
            if (instrs[v][i] != instrs[0][i]) {
               const unsigned d = dst_of(instrs[v][i]);

               CHECK(op_of(instrs[v][i]) == OP_MOVE48);
               CHECK(d == (unsigned)MALI_COMPUTE_SR_SPD_0 || d == (unsigned)MALI_COMPUTE_SR_TSD_0);
               diff++;
            }
         }
         CHECK(diff == 2u);
      }
   }

   printf("PresentKitCs_test: template %u/%u/%u B (%u instructions each)\n", sizes[0], sizes[1],
          sizes[2], sizes[0] / 8u);
   if (g_failures) {
      fprintf(stderr, "PresentKitCs_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("PresentKitCs_test: all passed\n");
   return 0;
}
