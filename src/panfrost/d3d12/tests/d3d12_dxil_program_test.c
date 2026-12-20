/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXIL 程序头的单测（meson test，套件 d3d12，名称 D12-DXIL-CONT）。
 *
 * 被测代码：d3d12_dxil_program.h。长度与容器部分表经 d3d12_shader_code_read_info。
 * 用例：
 *   1. 语料里的全部程序，哈希为运行时给出的 16 字节。cs_empty（888 字节）入口为
 *      计算，程序版本 0x00050060，222 个双字，DXIL 版本 0x100，位码偏移 16，位码
 *      864 字节，以 BC C0DE 开头。
 *   2. 类型 0～5、13、14、0xFFF0、0xFFFF；着色器模型 5.1、6.0、6.1、6.5、6.6、
 *      6.7、6.8、6.9：6.0～6.9 放行，5.1 与 6.10 拒绝；低 16 位带着高字节（0x0160）
 *      同样落在区间之外。放行时 model_major/model_minor 按低 16 位的高、低半字节
 *      填，调用方的缓冲一个字节都不改（位码指针仍指回它）。
 *   3. 可读字节数 0、7、8、24；程序长度 0、8、24；长度比可读字节多 1；位码偏移
 *      越过程序末尾；位码魔数末字节错 1。
 *   4. DXBC 容器里有 DXIL 部分、没有 DXIL 部分（SHEX 装主版本 6 与装合法令牌流
 *      各一份）；只有令牌流（DXBC 读法收下）；两个空指针。
 *   5. 上限：工作组 (1024,1,1) 与 (1,1,64) 接受，(1025,1,1)、(1,1,65)、(32,32,2)
 *      拒绝；共享内存 32768 接受、32772 拒绝；语料 cs_limits 的 1024×1×1 与
 *      32768 字节共享内存接受。
 *   6. 着色器模型 6.9 的程序头：语料 sm69_isspecial_f16 放行（模型 6.9、DXIL
 *      版本 0x109），同一份程序的低 16 位改写为 0x006a 时拒绝，原因行写出上限 6.9。
 *
 * 开发板实测：ShaderCodeHash 的 16 字节从 0x29 到 0xf0。计算入口的类型是 5。
 * 文档：D12-DXIL-CONT
 */

#include "d3d12_dxil_program.h"
#include "d3d12_dxil_corpus.h"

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

/* 开发板实测的 ShaderCodeHash。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

static const unsigned char other_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
   0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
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

static void
wr16(unsigned char *p, unsigned short v)
{
   memcpy(p, &v, sizeof(v));
}

/* 构造一个程序头。位码从第 24 字节起，偏移固定为 16。返回程序字节数。 */
static unsigned
build_program(unsigned char *buf, size_t cap, unsigned version,
              unsigned size_dwords, unsigned dxil_version, unsigned bc_off,
              unsigned bc_size, int good_magic)
{
   unsigned i;

   memset(buf, 0, cap);
   if (cap < D3D12_DXIL_PROGRAM_HEADER_SIZE)
      return 0;
   wr32(buf, version);
   wr32(buf + 4, size_dwords);
   wr32(buf + 8, D3D12_DXIL_FOURCC);
   wr32(buf + 12, dxil_version);
   wr32(buf + 16, bc_off);
   wr32(buf + 20, bc_size);
   for (i = 0; i < bc_size; i++) {
      unsigned pos = D3D12_DXIL_BITCODE_HEADER_OFFSET + bc_off + i;

      if (pos < cap)
         buf[pos] = (unsigned char)(0x11 + (i & 0xff));
   }
   if (good_magic && bc_size >= 4) {
      unsigned pos = D3D12_DXIL_BITCODE_HEADER_OFFSET + bc_off;

      if (pos + 4 <= cap) {
         buf[pos] = 'B';
         buf[pos + 1] = 'C';
         buf[pos + 2] = 0xC0;
         buf[pos + 3] = 0xDE;
      }
   }
   return size_dwords * 4u;
}

/* 最小的计算 6.0 程序：位码 4 字节，总长 28 字节。 */
static unsigned
build_cs60(unsigned char *buf, size_t cap, unsigned kind, unsigned low16,
           int good_magic)
{
   unsigned version = (kind << 16) | (low16 & 0xffffu);

   return build_program(buf, cap, version, 7, 0x100, 16, 4, good_magic);
}

static int
reason_has(const struct d3d12_dxil_program *prog, const char *part)
{
   return prog->reason != NULL && strstr(prog->reason, part) != NULL;
}

static void
expect_fail(const char *name, const void *code, size_t avail, unsigned entry,
            const unsigned char *hash, const char *part)
{
   struct d3d12_dxil_program prog;
   const char *reason;

   reason = d3d12_dxil_program_read(code, avail, entry, hash, &prog);
   if (reason == NULL || prog.reason != reason || !reason_has(&prog, part)) {
      fprintf(stderr, "FAIL %s: reason '%s', want '%s'\n", name,
              reason != NULL ? reason : "(null)", part);
      fails++;
      return;
   }
   if (hash != NULL &&
       memcmp(prog.hash, hash, D3D12_DXIL_SHADER_HASH_BYTES) != 0) {
      fprintf(stderr, "FAIL %s: hash not copied on reject\n", name);
      fails++;
   }
}

static void
case_corpus(void)
{
   unsigned i;

   for (i = 0; i < D3D12_DXIL_CORPUS_COUNT; i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[i];
      struct d3d12_dxil_program prog;
      const char *reason;
      unsigned version;
      unsigned dxil_version;
      unsigned bc_off;
      unsigned bc_size;
      const unsigned char *hash =
         i == D3D12_DXIL_CORPUS_CS_EMPTY ? board_hash : other_hash;

      CHECK(e->size >= D3D12_DXIL_PROGRAM_HEADER_SIZE);
      version = rd32(e->code);
      dxil_version = rd32(e->code + 12);
      bc_off = rd32(e->code + 16);
      bc_size = rd32(e->code + 20);
      reason = d3d12_dxil_program_read(e->code, e->size, e->kind, hash, &prog);
      if (reason != NULL) {
         fprintf(stderr, "FAIL corpus %s: %s\n", e->name, reason);
         fails++;
         continue;
      }
      CHECK(prog.reason == NULL);
      CHECK(prog.program_version == version);
      CHECK(prog.kind == e->kind);
      /* 语料里的模型按程序版本：已有的三份 6.0，6.x 的语料是 6.2～6.9 里放行的
       * 几档（6.6 的两份用于核对波大小拒绝与 64 位原子，6.8 的两份用于核对起点
       * 顶点号与扩展的比较采样，6.9 的三份用于核对长向量与 16 位特殊值判断）。 */
      CHECK(prog.model_major == ((version >> 4) & 0xfu) &&
            prog.model_minor == (version & 0xfu));
      CHECK((version & 0xffffu) >= D3D12_DXIL_SHADER_MODEL_6_0 &&
            (version & 0xffffu) <= D3D12_DXIL_SHADER_MODEL_6_9);
      CHECK(prog.dxil_version == dxil_version);
      CHECK(prog.bitcode_offset == bc_off);
      CHECK(prog.bitcode_size == bc_size);
      CHECK(prog.bitcode == e->code + D3D12_DXIL_BITCODE_HEADER_OFFSET + bc_off);
      CHECK(bc_size >= 4);
      CHECK(prog.bitcode[0] == 'B' && prog.bitcode[1] == 'C' &&
            prog.bitcode[2] == 0xC0 && prog.bitcode[3] == 0xDE);
      CHECK(memcmp(prog.hash, hash, D3D12_DXIL_SHADER_HASH_BYTES) == 0);
      CHECK(rd32(e->code + 4) * 4u == e->size);
   }

   {
      const struct d3d12_dxil_corpus_entry *cs_empty =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
      struct d3d12_dxil_program prog;

      CHECK(cs_empty->size == 888);
      d3d12_dxil_program_read(cs_empty->code, cs_empty->size,
                              D3D12_DXIL_SHADER_COMPUTE, board_hash, &prog);
      CHECK(prog.reason == NULL);
      CHECK(prog.program_version == 0x00050060u);
      CHECK(prog.dxil_version == 0x100);
      CHECK(prog.bitcode_offset == 16);
      CHECK(prog.bitcode_size == 864);
      CHECK(rd32(cs_empty->code + 4) == 222);
      printf("cs_empty: kind=%u model=%u.%u dxil=0x%x bitcode=%u hash_ok=1\n",
             prog.kind, prog.model_major, prog.model_minor, prog.dxil_version,
             prog.bitcode_size);
   }
   printf("corpus: %u programs accepted\n", (unsigned)D3D12_DXIL_CORPUS_COUNT);
}

/* 着色器模型 6.9 的程序头：语料 sm69_isspecial_f16 放行（模型 6.9、程序版本
 * 0x00050069、DXIL 版本 0x109），同一份程序的低 16 位改成 0x006a（6.10）时拒绝，
 * 原因行写出上限 6.9。 */
static void
case_sm69_header(void)
{
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM69_ISSPECIAL_F16];
   struct d3d12_dxil_program prog;
   unsigned char buf[2048];
   unsigned version;

   CHECK(e->size <= sizeof(buf));
   CHECK(d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                 other_hash, &prog) == NULL);
   CHECK(prog.model_major == 6 && prog.model_minor == 9);
   CHECK(prog.program_version == 0x00050069u);
   CHECK(prog.dxil_version == 0x109);
   printf("sm69 header: model %u.%u, dxil 0x%x accepted\n", prog.model_major,
          prog.model_minor, prog.dxil_version);

   /* 同一份程序的低 16 位改成 0x006a（6.10）：拒绝，原因行写出上限 6.9。 */
   memcpy(buf, e->code, e->size);
   version = (rd32(buf) & 0xffff0000u) | 0x006au;
   wr32(buf, version);
   expect_fail("sm69 header at 6.10", buf, e->size, D3D12_DXIL_SHADER_COMPUTE,
               other_hash, "is outside 6.0 to 6.9");
}

static void
case_kinds_and_models(void)
{
   static const unsigned kinds[] = {
      0, 1, 2, 3, 4, 5, 13, 14, 0xFFF0u, 0xFFFFu,
   };
   static const unsigned models[] = { 0x0051u, 0x0060u, 0x0061u, 0x0065u,
                                      0x0066u, 0x0067u, 0x0068u, 0x0069u,
                                      0x006Au };
   unsigned char buf[64];
   unsigned i;

   for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
      struct d3d12_dxil_program prog;
      char name[32];

      build_cs60(buf, sizeof(buf), kinds[i], D3D12_DXIL_SHADER_MODEL_6_0, 1);
      snprintf(name, sizeof(name), "kind %u", kinds[i]);
      if (kinds[i] == D3D12_DXIL_SHADER_COMPUTE) {
         const char *reason = d3d12_dxil_program_read(
            buf, 28, D3D12_DXIL_SHADER_COMPUTE, other_hash, &prog);

         CHECK(reason == NULL);
         CHECK(prog.kind == D3D12_DXIL_SHADER_COMPUTE);
         CHECK(prog.model_major == 6 && prog.model_minor == 0);
         CHECK(prog.dxil_version == 0x100);
         CHECK(prog.bitcode_size == 4);
         CHECK(prog.bitcode == buf + 24);
      } else {
         expect_fail(name, buf, 28, D3D12_DXIL_SHADER_COMPUTE, other_hash,
                     "does not match entry kind");
      }
   }

   for (i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
      struct d3d12_dxil_program prog;
      unsigned char copy[sizeof(buf)];
      unsigned n;
      char name[32];

      n = build_cs60(buf, sizeof(buf), D3D12_DXIL_SHADER_COMPUTE, models[i], 1);
      snprintf(name, sizeof(name), "model 0x%04x", models[i]);
      memcpy(copy, buf, sizeof(copy));
      if (models[i] >= D3D12_DXIL_SHADER_MODEL_6_0 &&
          models[i] <= D3D12_DXIL_SHADER_MODEL_6_9) {
         /* 放行的每一档：模型的两个半字节照低 16 位填，位码指针指回调用方的
          * 缓冲，读的过程一个字节都不改。 */
         CHECK(d3d12_dxil_program_read(buf, n, D3D12_DXIL_SHADER_COMPUTE,
                                       other_hash, &prog) == NULL);
         CHECK(prog.model_major == ((models[i] >> 4) & 0xfu) &&
               prog.model_minor == (models[i] & 0xfu));
         CHECK(prog.program_version == (0x00050000u | models[i]));
         CHECK(prog.bitcode == buf + 24);
         CHECK(memcmp(buf, copy, n) == 0);
      } else {
         expect_fail(name, buf, n, D3D12_DXIL_SHADER_COMPUTE, other_hash,
                     "is outside 6.0 to 6.9");
         CHECK(memcmp(buf, copy, n) == 0);
      }
   }

   /* 位 15:8 不是 0 时，低 16 位落在 6.0～6.9 之外。 */
   build_program(buf, sizeof(buf), 0x00050160u, 7, 0x100, 16, 4, 1);
   expect_fail("low16 extra", buf, 28, D3D12_DXIL_SHADER_COMPUTE, other_hash,
               "is outside 6.0 to 6.9");

   /* 像素入口接受像素 6.0，拒绝计算 6.0。 */
   build_cs60(buf, sizeof(buf), D3D12_DXIL_SHADER_PIXEL,
              D3D12_DXIL_SHADER_MODEL_6_0, 1);
   {
      struct d3d12_dxil_program prog;

      CHECK(d3d12_dxil_program_read(buf, 28, D3D12_DXIL_SHADER_PIXEL,
                                    other_hash, &prog) == NULL);
      CHECK(prog.kind == D3D12_DXIL_SHADER_PIXEL);
   }
   build_cs60(buf, sizeof(buf), D3D12_DXIL_SHADER_COMPUTE,
              D3D12_DXIL_SHADER_MODEL_6_0, 1);
   expect_fail("compute at pixel entry", buf, 28, D3D12_DXIL_SHADER_PIXEL,
               other_hash, "does not match entry kind");

   /* DXIL 版本只记录，不参与拒绝。 */
   build_program(buf, sizeof(buf), 0x00050060u, 7, 0x101, 16, 4, 1);
   {
      struct d3d12_dxil_program prog;

      CHECK(d3d12_dxil_program_read(buf, 28, D3D12_DXIL_SHADER_COMPUTE,
                                    other_hash, &prog) == NULL);
      CHECK(prog.dxil_version == 0x101);
   }
}

static void
case_bounds(void)
{
   unsigned char buf[128];
   unsigned n;
   const struct d3d12_dxil_corpus_entry *cs_empty =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];

   n = build_cs60(buf, sizeof(buf), D3D12_DXIL_SHADER_COMPUTE,
                  D3D12_DXIL_SHADER_MODEL_6_0, 1);
   CHECK(n == 28);

   expect_fail("avail 0", buf, 0, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "fewer than 12");
   expect_fail("avail 7", buf, 7, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "fewer than 12");
   expect_fail("avail 8", buf, 8, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "fewer than 12");
   expect_fail("avail 24", buf, 24, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "exceeds the readable");
   expect_fail("avail one short", buf, 27, D3D12_DXIL_SHADER_COMPUTE,
               board_hash, "exceeds the readable");

   /* 程序长度 0 与 8：头能读完，长度小于 24 字节。 */
   build_program(buf, sizeof(buf), 0x00050060u, 0, 0x100, 16, 0, 0);
   expect_fail("size 0", buf, 32, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "smaller than the 24-byte header");
   build_program(buf, sizeof(buf), 0x00050060u, 2, 0x100, 16, 0, 0);
   expect_fail("size 8", buf, 32, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "smaller than the 24-byte header");

   /* 程序长度 24：位码声明在头之外。 */
   build_program(buf, sizeof(buf), 0x00050060u, 6, 0x100, 16, 4, 1);
   expect_fail("size 24", buf, 24, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "bitcode outside");

   /* 位码偏移越过程序末尾。程序 40 字节，偏移 20 加 16 字节位码超出末尾。 */
   build_program(buf, sizeof(buf), 0x00050060u, 10, 0x100, 20, 16, 1);
   expect_fail("offset past end", buf, 40, D3D12_DXIL_SHADER_COMPUTE,
               board_hash, "bitcode outside");

   /* 魔数末字节是 0xDF。合法的末字节是 0xDE。 */
   n = build_cs60(buf, sizeof(buf), D3D12_DXIL_SHADER_COMPUTE,
                  D3D12_DXIL_SHADER_MODEL_6_0, 1);
   buf[27] = 0xDF;
   expect_fail("magic off by one", buf, n, D3D12_DXIL_SHADER_COMPUTE,
               board_hash, "not BC C0DE");
   expect_fail("magic off by one bytes", buf, n, D3D12_DXIL_SHADER_COMPUTE,
               board_hash, "first4=42 43 c0 df");

   /* 位码长度为 0：没有 4 字节可写。 */
   build_program(buf, sizeof(buf), 0x00050060u, 6, 0x100, 16, 0, 0);
   expect_fail("empty bitcode", buf, 24, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "first4=absent");

   expect_fail("cs_empty one short", cs_empty->code, cs_empty->size - 1,
               D3D12_DXIL_SHADER_COMPUTE, board_hash, "exceeds the readable");
}

/* 一个部分：FourCC 与数据。返回容器总字节数。 */
static unsigned
build_container(unsigned char *buf, size_t cap, unsigned fourcc,
                const unsigned char *payload, unsigned payload_size)
{
   unsigned total = D3D12_DXBC_HEADER_SIZE + 4u + 8u + payload_size;
   unsigned i;

   if (total > cap) {
      CHECK(0);
      return 0;
   }
   memset(buf, 0, cap);
   memcpy(buf, "DXBC", 4);
   for (i = 0; i < 16; i++)
      buf[4 + i] = (unsigned char)(0xA0 + i);
   wr16(buf + 20, 1);
   wr16(buf + 22, 0);
   wr32(buf + 24, total);
   wr32(buf + 28, 1);
   wr32(buf + 32, 36);
   wr32(buf + 36, fourcc);
   wr32(buf + 40, payload_size);
   if (payload_size > 0)
      memcpy(buf + 44, payload, payload_size);
   return total;
}

static void
case_container_and_null(void)
{
   unsigned char program[64];
   static unsigned char container[4096];
   unsigned program_size;
   unsigned total;
   struct d3d12_dxil_program prog;
   const struct d3d12_dxil_corpus_entry *cs_empty =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   unsigned char token[32];

   program_size = build_cs60(program, sizeof(program),
                             D3D12_DXIL_SHADER_COMPUTE,
                             D3D12_DXIL_SHADER_MODEL_6_0, 1);
   total = build_container(container, sizeof(container), D3D12_DXIL_FOURCC,
                           program, program_size);
   CHECK(d3d12_dxil_program_read(container, total, D3D12_DXIL_SHADER_COMPUTE,
                                 board_hash, &prog) == NULL);
   CHECK(prog.bitcode == container + 44 + 24);
   CHECK(prog.bitcode_size == 4);
   CHECK(memcmp(prog.bitcode, program + 24, 4) == 0);
   CHECK(memcmp(prog.hash, board_hash, D3D12_DXIL_SHADER_HASH_BYTES) == 0);

   total = build_container(container, sizeof(container), D3D12_DXIL_FOURCC,
                           cs_empty->code, cs_empty->size);
   CHECK(d3d12_dxil_program_read(container, total, D3D12_DXIL_SHADER_COMPUTE,
                                 board_hash, &prog) == NULL);
   CHECK(prog.program_version == 0x00050060u);
   CHECK(prog.bitcode_size == 864);
   CHECK(memcmp(prog.bitcode, cs_empty->code + 24, 864) == 0);

   total = build_container(container, sizeof(container),
                           (unsigned)'S' | ((unsigned)'H' << 8) |
                              ((unsigned)'E' << 16) | ((unsigned)'X' << 24),
                           program, 8);
   /* SHEX 部分的数据按令牌流读：build_cs60 的前 8 字节是版本 0x00050060，
    * 主版本 6 不在 4、5 之内。 */
   expect_fail("container without DXIL", container, total,
               D3D12_DXIL_SHADER_COMPUTE, board_hash, "is not 4 or 5");

   /* SHEX 部分装合法的令牌流：收下，令牌流从部分数据取出。 */
   memset(token, 0, sizeof(token));
   wr32(token, 0x00050050u);
   wr32(token + 4, 8);
   total = build_container(container, sizeof(container),
                           (unsigned)'S' | ((unsigned)'H' << 8) |
                              ((unsigned)'E' << 16) | ((unsigned)'X' << 24),
                           token, 32);
   CHECK(d3d12_dxil_program_read(container, total, D3D12_DXIL_SHADER_COMPUTE,
                                 board_hash, &prog) == NULL);
   CHECK(prog.reason == NULL);
   CHECK(prog.bytecode == D3D12_DXBC_BYTECODE_DXBC);
   CHECK(prog.kind == D3D12_DXIL_SHADER_COMPUTE);
   CHECK(prog.model_major == 5 && prog.model_minor == 0);
   CHECK(prog.token == container + 44 && prog.token_size == 32);
   CHECK(prog.bitcode == NULL && prog.bitcode_size == 0);

   /* 容器总大小比可读字节多 1。 */
   total = build_container(container, sizeof(container), D3D12_DXIL_FOURCC,
                           program, program_size);
   wr32(container + 24, total + 1);
   expect_fail("container size plus one", container, total,
               D3D12_DXIL_SHADER_COMPUTE, board_hash, "exceeds the readable");

   memset(token, 0, sizeof(token));
   wr32(token, 0x00050051u);
   wr32(token + 4, 8);
   /* 只有令牌流：交给 DXBC 的读法收下（计算入口与令牌流的种类相符）。 */
   CHECK(d3d12_dxil_program_read(token, sizeof(token),
                                 D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                 &prog) == NULL);
   CHECK(prog.reason == NULL);
   CHECK(prog.bytecode == D3D12_DXBC_BYTECODE_DXBC);
   CHECK(prog.kind == D3D12_DXIL_SHADER_COMPUTE);
   CHECK(prog.model_major == 5 && prog.model_minor == 1);
   CHECK(prog.program_version == 0x00050051u);
   CHECK(prog.token == token && prog.token_size == sizeof(token));
   CHECK(prog.bitcode == NULL && prog.bitcode_size == 0);
   CHECK(memcmp(prog.hash, board_hash, D3D12_DXIL_SHADER_HASH_BYTES) == 0);

   expect_fail("null code", NULL, 0, D3D12_DXIL_SHADER_COMPUTE, board_hash,
               "pShaderCode=NULL");
   {
      const char *reason = d3d12_dxil_program_read(
         program, program_size, D3D12_DXIL_SHADER_COMPUTE, NULL, &prog);

      CHECK(reason != NULL && strstr(reason, "ShaderCodeHash=NULL") != NULL);
      CHECK(prog.hash[0] == 0 && prog.hash[15] == 0);
   }
   {
      const char *reason = d3d12_dxil_program_read(
         NULL, 888, D3D12_DXIL_SHADER_COMPUTE, board_hash, &prog);

      CHECK(reason != NULL && strstr(reason, "pShaderCode=NULL") != NULL);
      CHECK(memcmp(prog.hash, board_hash, D3D12_DXIL_SHADER_HASH_BYTES) == 0);
   }
}

/* ---- 5. 计算阶段的上限 ----------------------------------------------------- */

/* 一项取值与是否接受。失败时再核对原因串里写出的字段与取值。 */
struct limit_case {
   unsigned x, y, z, shared;
   int accept;
   const char *part;
};

static void
case_limits(void)
{
   static const struct limit_case cases[] = {
      /* 三个维度各取上限与上限加一；乘积取 1024、2048 与三个维度相乘。 */
      { 1, 1, 1, 0, 1, NULL },
      { 1024, 1, 1, 0, 1, NULL },
      { 1, 1, 64, 0, 1, NULL },
      { 32, 32, 1, 0, 1, NULL },
      { 1025, 1, 1, 0, 0, "workgroup x=1025 exceeds 1024" },
      { 1, 1025, 1, 0, 0, "workgroup y=1025 exceeds 1024" },
      { 1, 1, 65, 0, 0, "workgroup z=65 exceeds 64" },
      { 32, 32, 2, 0, 0, "workgroup 32x32x2 is 2048 threads, which exceeds "
                          "1024 threads per group" },
      { 1024, 1024, 64, 0, 0, "is 67108864 threads, which exceeds 1024 "
                               "threads per group" }, /* 三维都合法、乘积超限 */
      /* 共享内存的边界，其余取值合法。 */
      { 1024, 1, 1, 32768, 1, NULL },
      { 1024, 1, 1, 32772, 0, "shared memory 32772 bytes exceeds 32768 bytes" },
      { 1, 1, 1, 32768, 1, NULL },
      { 1, 1, 1, 32772, 0, "shared memory 32772 bytes exceeds 32768 bytes" },
   };
   const struct d3d12_dxil_corpus_entry *cs_limits =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_LIMITS];
   char want[192];
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct d3d12_dxil_limits out;
      const char *reason;

      memset(&out, 0, sizeof(out));
      reason = d3d12_dxil_program_check_limits(cases[i].x, cases[i].y,
                                               cases[i].z, cases[i].shared,
                                               &out);
      CHECK((reason == NULL) == (cases[i].accept != 0));
      CHECK(out.workgroup[0] == cases[i].x && out.workgroup[1] == cases[i].y &&
            out.workgroup[2] == cases[i].z);
      CHECK(out.shared_bytes == cases[i].shared);
      CHECK(out.threads ==
            cases[i].x * cases[i].y * cases[i].z);
      if (cases[i].accept) {
         CHECK(out.reason == NULL && out.reason_text[0] == '\0');
      } else {
         CHECK(reason == out.reason && reason == out.reason_text);
         CHECK(strstr(reason, cases[i].part) != NULL);
      }
   }

   /* 语料 cs_limits：1024×1×1，8192 个 uint 的 groupshared 共 32768 字节。
    * 工作组与共享内存都在边界上，接受。 */
   {
      struct d3d12_dxil_limits out;

      CHECK(cs_limits->workgroup_x == 1024);
      CHECK(d3d12_dxil_program_check_limits(
               cs_limits->workgroup_x, cs_limits->workgroup_y,
               cs_limits->workgroup_z, 8192u * 4u, &out) == NULL);
      CHECK(out.threads == 1024 && out.shared_bytes == 32768);
      snprintf(want, sizeof(want),
               "limits: cs_limits %ux%ux%u, %u shared bytes accepted",
               out.workgroup[0], out.workgroup[1], out.workgroup[2],
               out.shared_bytes);
      printf("%s\n", want);
   }

   /* 三维都在上限以内、乘积越过上限：原因串写出乘积与上限。 */
   {
      struct d3d12_dxil_limits out;

      CHECK(d3d12_dxil_program_check_limits(1024, 1024, 2, 0, &out) != NULL);
      CHECK(strstr(out.reason, "2097152 threads") != NULL);
   }
   printf("limits: 13 cases, boundaries at 1024/64 threads and 32768 bytes\n");
}

int
main(void)
{
   case_corpus();
   case_sm69_header();
   case_kinds_and_models();
   case_bounds();
   case_container_and_null();
   case_limits();
   printf("d3d12_dxil_program_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
