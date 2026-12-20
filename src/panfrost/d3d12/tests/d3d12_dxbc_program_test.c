/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 令牌流与容器的单测（meson test，套件 d3d12，名称 D12-GSH-DXBC）。
 *
 * 被测代码：d3d12_dxbc_program.h 与 d3d12_dxil_program.h 里交给 DXBC 读法的
 * 分路。纯函数在头文件里；长度与容器部分表经 d3d12_shader_code_read_info。
 * 用例：
 *   1. 四份 fxc 语料（cs_5_0、vs_5_0、ps_5_0、vs_5_1）的两种形式：DDI 形式的
 *      令牌流与 fxc 的完整容器，d3d12_dxbc_program_read 与
 *      d3d12_dxil_program_read 都交出字节码种类 DXBC、种类、版本与令牌流长度；
 *      容器里取出的令牌流与语料保存的字节相同；入口种类不符时按同一条原因串
 *      拒绝；哈希在 DXBC 路径上同样复制。
 *   2. 令牌流的规则：主版本 3～6 与种类 0～15 的全组合（收 4、5 与 0～5，其余
 *      拒绝）、种类 0xFFF0、长度 0、1、2 与越界、可读字节不足 8；经
 *      d3d12_dxil_program_read 时可读字节不足 12 仍按头不完整拒绝（原因串不变）。
 *   3. 容器的规则：SHEX 部分装合法令牌流时收下；装主版本 6 的令牌流时拒绝；
 *      令牌流长度越出部分数据时拒绝；三种部分都没有时拒绝；DXIL 部分按 DXIL
 *      分类；容器头不完整时按容器头拒绝。
 *
 * 语料是 fxc（Windows SDK 10.0.26100.0）编出的真实 DXBC 容器与其中 SHEX 部分
 * 的数据（生成脚本 tests/dxbc/gen_dxbc_corpus.py）。令牌流的取值按
 * d3d12TokenizedProgramFormat.hpp 的取值范围输入
 * （主版本 3～6、种类 0～15 与保留值 0xFFF0）。
 * 文档：D12-GSH-DXBC
 */

#include "d3d12_dxil_program.h"
#include "d3d12_dxbc_corpus.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

static unsigned
rd32(const unsigned char *p)
{
   unsigned v;

   memcpy(&v, p, sizeof(v));
   return v;
}

static void
wr32(unsigned char *p, unsigned v)
{
   memcpy(p, &v, sizeof(v));
}

static int
reason_has(const char *reason, const char *part)
{
   return reason != NULL && strstr(reason, part) != NULL;
}

/* 读令牌流：接受时核对字节码种类、种类、版本、长度与指针，返回原因（NULL 表示
 * 接受）。 */
static const char *
expect_token(struct d3d12_dxbc_program *prog, const void *code, size_t avail,
             unsigned want_version, unsigned want_kind, unsigned want_size,
             const unsigned char *want_token)
{
   const char *reason = d3d12_dxbc_program_read(code, avail, prog);

   if (reason != NULL)
      return reason;
   if (prog->reason != NULL || prog->bytecode != D3D12_DXBC_BYTECODE_DXBC ||
       prog->program_version != want_version || prog->kind != want_kind ||
       prog->code_size != want_size ||
       (want_token != NULL && prog->token != want_token))
      return "fields do not match";
   return NULL;
}

/* ---- 1. 语料 --------------------------------------------------------------- */

static void
case_corpus(void)
{
   unsigned i;

   for (i = 0; i < D3D12_DXBC_CORPUS_COUNT; i++) {
      const struct d3d12_dxbc_corpus_entry *e = &d3d12_dxbc_corpus[i];
      struct d3d12_dxbc_program prog;
      struct d3d12_dxil_program dxil;
      const char *reason;

      CHECK(e->token_size >= 8);
      CHECK(rd32(e->token) == e->program_version);
      CHECK(rd32(e->token + 4) * 4u == e->token_size);

      /* DDI 形式：运行时直接传令牌流。 */
      reason = expect_token(&prog, e->token, e->token_size, e->program_version,
                            e->kind, e->token_size, e->token);
      if (reason != NULL) {
         fprintf(stderr, "FAIL corpus %s token: %s\n", e->name, reason);
         fails++;
         continue;
      }
      CHECK(prog.model_major == ((e->program_version >> 4) & 0xfu));
      CHECK(prog.model_minor == (e->program_version & 0xfu));

      /* 完整容器：令牌流从容器里的 SHEX 部分取出，与语料保存的字节相同。 */
      reason = expect_token(&prog, e->container, e->container_size,
                            e->program_version, e->kind, e->token_size, NULL);
      if (reason != NULL) {
         fprintf(stderr, "FAIL corpus %s container: %s\n", e->name, reason);
         fails++;
         continue;
      }
      CHECK(prog.token >= e->container &&
            prog.token + prog.code_size <= e->container + e->container_size);
      CHECK(memcmp(prog.token, e->token, e->token_size) == 0);

      /* 经 d3d12_dxil_program_read 的分路：入口种类相符时收下，DXBC 的字段齐全，
       * 位码与 DXIL 版本不用；哈希同样复制。 */
      reason = d3d12_dxil_program_read(e->token, e->token_size, e->kind,
                                       board_hash, &dxil);
      if (reason != NULL) {
         fprintf(stderr, "FAIL corpus %s via dxil read: %s\n", e->name, reason);
         fails++;
         continue;
      }
      CHECK(dxil.reason == NULL);
      CHECK(dxil.bytecode == D3D12_DXBC_BYTECODE_DXBC);
      CHECK(dxil.kind == e->kind);
      CHECK(dxil.program_version == e->program_version);
      CHECK(dxil.token == e->token && dxil.token_size == e->token_size);
      CHECK(dxil.bitcode == NULL && dxil.bitcode_size == 0 &&
            dxil.dxil_version == 0);
      CHECK(memcmp(dxil.hash, board_hash, sizeof(board_hash)) == 0);

      /* 入口种类不符：原因串与 DXIL 路径相同。 */
      reason = d3d12_dxil_program_read(e->token, e->token_size,
                                       e->kind == 1 ? 5 : 1, board_hash,
                                       &dxil);
      CHECK(reason_has(reason, "does not match entry kind"));
   }
   printf("corpus: %u dxbc entries accepted\n",
          (unsigned)D3D12_DXBC_CORPUS_COUNT);
}

/* ---- 2. 令牌流的规则 -------------------------------------------------------- */

static unsigned
build_token(unsigned char *buf, unsigned kind, unsigned major, unsigned minor,
            unsigned dwords)
{
   wr32(buf, (kind << 16) | ((major & 0xfu) << 4) | (minor & 0xfu));
   wr32(buf + 4, dwords);
   return 8u;
}

static void
case_token_rules(void)
{
   static const unsigned majors[] = { 3, 4, 5, 6 };
   unsigned char token[16];
   struct d3d12_dxbc_program prog;
   struct d3d12_dxil_program dxil;
   const char *reason;
   unsigned kind;
   unsigned major;

   /* 主版本 3～6 与种类 0～15 的全组合：收主版本 4、5 与种类 0～5。 */
   for (major = 0; major < 4; major++) {
      for (kind = 0; kind < 16; kind++) {
         int accepted = majors[major] >= 4 && majors[major] <= 5 && kind <= 5;

         build_token(token, kind, majors[major], 0, 2);
         reason = d3d12_dxbc_program_read(token, 8, &prog);
         if (accepted) {
            if (reason != NULL) {
               fprintf(stderr, "FAIL token kind %u major %u: %s\n", kind,
                       majors[major], reason);
               fails++;
            }
            CHECK(prog.kind == kind && prog.model_major == majors[major]);
            CHECK(prog.code_size == 8 && prog.token == token);
         } else if (kind > 5) {
            CHECK(reason_has(reason, "is outside 0 (pixel) to 5"));
         } else {
            CHECK(reason_has(reason, "is not 4 or 5"));
         }
      }
   }

   /* 种类 0xFFF0（D3D11_SB_RESERVED0）：令牌流不收。 */
   build_token(token, 0xFFF0u, 5, 0, 2);
   reason = d3d12_dxbc_program_read(token, 8, &prog);
   CHECK(reason_has(reason, "is outside 0 (pixel) to 5"));

   /* 长度 0 与 1：小于 2 个双字。 */
   build_token(token, 5, 5, 0, 0);
   reason = d3d12_dxbc_program_read(token, 8, &prog);
   CHECK(reason_has(reason, "is smaller than 2"));
   build_token(token, 5, 5, 0, 1);
   reason = d3d12_dxbc_program_read(token, 8, &prog);
   CHECK(reason_has(reason, "is smaller than 2"));

   /* 长度 2：最小的一份，8 字节可读时收下。 */
   build_token(token, 5, 5, 0, 2);
   reason = d3d12_dxbc_program_read(token, 8, &prog);
   CHECK(reason == NULL && prog.code_size == 8);

   /* 长度越界：3 个双字只有 8 字节可读。 */
   build_token(token, 5, 5, 0, 3);
   reason = d3d12_dxbc_program_read(token, 8, &prog);
   CHECK(reason_has(reason, "exceeds the readable memory"));

   /* 可读字节不足 8：版本令牌与长度读不全。 */
   reason = d3d12_dxbc_program_read(token, 7, &prog);
   CHECK(reason_has(reason, "needs the 8-byte version token and length"));

   /* 经 d3d12_dxil_program_read：可读字节不足 12 时仍按头不完整拒绝，
    * 原因串不变；不足 8 的令牌流同样落在这条拒绝上。后面的用例读到 12 字节起
    * 会看第 3 个双字，先清零缓冲，第 3 个双字不是 'DXIL' 才按令牌流分路。 */
   memset(token, 0, sizeof(token));
   build_token(token, 5, 5, 0, 2);
   reason = d3d12_dxil_program_read(token, 8, D3D12_DXIL_SHADER_COMPUTE,
                                    board_hash, &dxil);
   CHECK(reason_has(reason, "fewer than 12"));
   reason = d3d12_dxil_program_read(token, 11, D3D12_DXIL_SHADER_COMPUTE,
                                    board_hash, &dxil);
   CHECK(reason_has(reason, "fewer than 12"));

   /* 可读 12 字节起交给 DXBC 的读法：长度 2 收下；全 0 的版本令牌按主版本 0
    * 拒绝。 */
   reason = d3d12_dxil_program_read(token, 12, D3D12_DXIL_SHADER_COMPUTE,
                                    board_hash, &dxil);
   CHECK(reason == NULL && dxil.bytecode == D3D12_DXBC_BYTECODE_DXBC &&
         dxil.token_size == 8);
   memset(token, 0, sizeof(token));
   reason = d3d12_dxil_program_read(token, 12, D3D12_DXIL_SHADER_COMPUTE,
                                    board_hash, &dxil);
   CHECK(reason_has(reason, "is not 4 or 5"));
   printf("token rules: majors 3-6 x kinds 0-15, lengths 0/1/2/3 ok\n");
}

/* ---- 3. 容器的规则 ---------------------------------------------------------- */

/* 一个部分的容器。返回容器总字节数。 */
static unsigned
build_container(unsigned char *buf, size_t cap, unsigned fourcc,
                const unsigned char *payload, unsigned payload_size)
{
   unsigned total = D3D12_DXBC_HEADER_SIZE + 4u + 8u + payload_size;

   if (total > cap) {
      CHECK(0);
      return 0;
   }
   memset(buf, 0, cap);
   memcpy(buf, "DXBC", 4);
   wr32(buf + 20, 1);
   wr32(buf + 22, 0);
   wr32(buf + 24, total);
   wr32(buf + 28, 1);
   wr32(buf + 32, 36);
   wr32(buf + 36, fourcc);
   wr32(buf + 40, payload_size);
   if (payload_size > 0)
      memcpy(buf + 44, payload, payload_size);
   return total;
}

/* 最小的计算 6.0 程序头，作为 DXIL 部分的数据。 */
static unsigned
build_dxil_part(unsigned char *buf)
{
   wr32(buf, 0x00050060u);
   wr32(buf + 4, 7);
   wr32(buf + 8, D3D12_DXIL_FOURCC);
   wr32(buf + 12, 0x100);
   wr32(buf + 16, 16);
   wr32(buf + 20, 4);
   wr32(buf + 24, 'B');
   wr32(buf + 25, 'C');
   wr32(buf + 26, 0xC0);
   wr32(buf + 27, 0xDE);
   return 28u;
}

static void
case_container_rules(void)
{
   static unsigned char container[4096];
   unsigned char token[32];
   unsigned char part[64];
   unsigned total;
   struct d3d12_dxbc_program prog;
   struct d3d12_dxil_program dxil;
   const char *reason;

   /* SHEX 部分装合法令牌流：令牌流从部分数据取出。 */
   build_token(token, 5, 5, 0, 8);
   total = build_container(container, sizeof(container), D3D12_SHEX_FOURCC,
                           token, 32);
   reason = d3d12_dxbc_program_read(container, total, &prog);
   CHECK(reason == NULL && prog.bytecode == D3D12_DXBC_BYTECODE_DXBC);
   CHECK(prog.program_version == 0x00050050u && prog.kind == 5);
   CHECK(prog.code_size == 32 && prog.token == container + 44);
   reason = d3d12_dxil_program_read(container, total,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &dxil);
   CHECK(reason == NULL && dxil.bytecode == D3D12_DXBC_BYTECODE_DXBC &&
         dxil.token == container + 44 && dxil.token_size == 32);

   /* SHDR 部分同样收（SM 4.x 的程序数据）。 */
   total = build_container(container, sizeof(container), D3D12_SHDR_FOURCC,
                           token, 32);
   reason = d3d12_dxil_program_read(container, total,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &dxil);
   CHECK(reason == NULL && dxil.bytecode == D3D12_DXBC_BYTECODE_DXBC);

   /* SHEX 部分装主版本 6 的令牌流：DXBC 读法拒绝。 */
   build_token(token, 5, 6, 0, 8);
   total = build_container(container, sizeof(container), D3D12_SHEX_FOURCC,
                           token, 32);
   reason = d3d12_dxil_program_read(container, total,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &dxil);
   CHECK(reason_has(reason, "is not 4 or 5"));

   /* 令牌流长度越出部分数据：容器头合法，部分头里的数据只有 8 字节。 */
   build_token(token, 5, 5, 0, 8);
   total = build_container(container, sizeof(container), D3D12_SHEX_FOURCC,
                           token, 8);
   reason = d3d12_dxil_program_read(container, total,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &dxil);
   CHECK(reason_has(reason, "exceeds the readable memory"));

   /* DXIL、SHEX 与 SHDR 都没有：拒绝。 */
   part[0] = 0;
   total = build_container(container, sizeof(container), 'STAT', part, 4);
   reason = d3d12_dxil_program_read(container, total,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &dxil);
   CHECK(reason_has(reason, "no DXIL, SHEX or SHDR part"));

   /* DXIL 部分：按 DXIL 分类，交出程序头里的种类、版本与长度；位码的核对归
    * d3d12_dxil_program.h。 */
   total = build_dxil_part(part);
   total = build_container(container, sizeof(container), D3D12_DXIL_FOURCC,
                           part, total);
   reason = d3d12_dxbc_program_read(container, total, &prog);
   CHECK(reason == NULL && prog.bytecode == D3D12_DXBC_BYTECODE_DXIL);
   CHECK(prog.program_version == 0x00050060u && prog.kind == 5);
   CHECK(prog.model_major == 6 && prog.model_minor == 0);
   CHECK(prog.code_size == 28 && prog.token == NULL);

   /* 容器头不完整：总大小超出可读字节，按容器头拒绝。 */
   build_token(token, 5, 5, 0, 8);
   total = build_container(container, sizeof(container), D3D12_SHEX_FOURCC,
                           token, 32);
   wr32(container + 24, total + 1);
   reason = d3d12_dxil_program_read(container, total,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &dxil);
   CHECK(reason_has(reason, "exceeds the readable memory"));
   printf("container rules: SHEX/SHDR/none/DXIL part ok\n");
}

int
main(void)
{
   case_corpus();
   case_token_rules();
   case_container_rules();
   if (fails != 0) {
      fprintf(stderr, "d3d12_dxbc_program_test: %d failures\n", fails);
      return 1;
   }
   printf("d3d12_dxbc_program_test: ok\n");
   return 0;
}
