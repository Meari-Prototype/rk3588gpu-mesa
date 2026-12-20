/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器与管线状态参数日志的单测（meson test，套件 d3d12，名称按被测模块的
 * 文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_pipeline_trace.c（静态库 d3d12umd_fe）。用例：
 *   1. 代码解析：DXIL 程序（开发板那一类 cs_6_0）与它的各处越界（程序头不全、长度
 *      小于头、长度超出可读范围、位码越界、位码魔数不对）；DXBC 容器与它的各处
 *      越界；pShaderCode 为空；两种头都不是；落盘字节数的各分支。
 *   2. FourCC 文本与十六进制的一行。
 *   3. 三种行：着色器行与计算 PSO 行逐字核对（取开发板的实际参数）；开头很长时
 *      按段换续行、每行不超过正文预算、不截断；图形 PSO 句柄全不为空时不截断；
 *      销毁行。
 *   4. 签名条目：开发板实测的内部顶点着色器（没有输入，一个 SV_Position 输出）
 *      逐条写出五个字段；一组输入条目同样逐条写出。
 *   5. 可读字节数：一页已提交、下一页只保留时，从页首量出 4096、从页中量出 2048。
 *   6. 程序版本的文本（cs_6_0 等）。
 *   7. 参数日志：详细开关打开时前 8 次调用写参数全文，字段次序与措辞与未接入后端时
 *      相同而开头是 ddi trace；之后只计数，汇总行照旧；关闭时一行也不写。
 *
 * 输入说明：参数取自开发板实测的 d3d12probe -device 的实际值
 * （开发板实测：设备
 * 00000280871418D0，空根签名 0000028087172A90，着色器 0000028087194840，
 * ShaderCodeHash 29a4312707fb6d52260225ae95006af0，IOSignatures 两份签名都是 0 项，
 * 代码前 4 字节 0x00050060；PSO 的 SampleMask 0xffffffff、SampleDesc 1/0、
 * NodeMask 1）。代码本身尚无开发板实测，按 DXIL 程序头的格式构造：程序版本
 * 0x00050060（计算着色器 6.0）、以双字计的长度、'DXIL'、DXIL 版本 0x100、位码偏移
 * 16、位码以 'B' 'C' 0xC0 0xDE 开头（布局同 mesa
 * src/microsoft/compiler/dxil_container.c 的 dxil_container_add_module）。
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_log.h"
#include "d3d12_log_rules.h"
#include "d3d12_pipeline_trace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

#define N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* 日志收集器：每行原样存进线性缓冲，含前缀与行尾换行。 */
static char sink_buf[256 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t len = strlen(sub);
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* 格式化函数的收集器：每行一格。 */
struct lines {
   char line[8][D3D12_LOG_BODY_MAX + 1];
   int n;
};

static void
lines_emit(const char *line, void *user)
{
   struct lines *l = (struct lines *)user;

   if (l->n < (int)N_ELEMENTS(l->line))
      snprintf(l->line[l->n], sizeof(l->line[0]), "%s", line);
   l->n++;
}

/* 开发板的句柄值（见文件头的输入说明）。 */
#define BOARD_DEVICE ((void *)(UINT_PTR)0x00000280871418D0ull)
#define BOARD_ROOT_SIGNATURE ((void *)(UINT_PTR)0x0000028087172A90ull)
#define BOARD_SHADER ((void *)(UINT_PTR)0x0000028087194840ull)
#define BOARD_IOSIG ((void *)(UINT_PTR)0x0000028087194260ull)
#define BOARD_PSO ((void *)(UINT_PTR)0x0000028087194AC0ull)
#define BOARD_RT_PSO ((void *)(UINT_PTR)0x00000280871948C0ull)

static const unsigned char board_hash[16] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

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

static unsigned
fourcc(const char *s)
{
   return (unsigned)(unsigned char)s[0] | ((unsigned)(unsigned char)s[1] << 8) |
          ((unsigned)(unsigned char)s[2] << 16) |
          ((unsigned)(unsigned char)s[3] << 24);
}

/* 按 DXIL 程序头的格式构造一个程序：程序头 8 字节、位码头 16 字节、位码
 * bitcode_size 字节（'B' 'C' 0xC0 0xDE 开头，其余按下标填）。返回总字节数。 */
static unsigned
build_dxil(UINT *buf_u, size_t buf_size, unsigned program_version,
           unsigned bitcode_size)
{
   unsigned char *buf = (unsigned char *)buf_u;
   unsigned total = D3D12_DXIL_PROGRAM_HEADER_SIZE + bitcode_size;
   unsigned i;

   memset(buf, 0, buf_size);
   wr32(buf, program_version);
   wr32(buf + 4, total / 4);
   wr32(buf + 8, D3D12_DXIL_FOURCC);
   wr32(buf + 12, 0x100);
   wr32(buf + 16, 16);
   wr32(buf + 20, bitcode_size);
   for (i = 0; i < bitcode_size; i++)
      buf[24 + i] = (unsigned char)(i * 7);
   buf[24] = 'B';
   buf[25] = 'C';
   buf[26] = 0xC0;
   buf[27] = 0xDE;
   return total;
}

/* 按 DXBC 容器格式构造一个容器：头 32 字节、偏移表、各部分（头 8 字节加数据，
 * 数据填 0x5A）。返回总大小。 */
static unsigned
build_container(UINT *buf_u, size_t buf_size, const char *const *names,
                const unsigned *sizes, unsigned count)
{
   unsigned char *buf = (unsigned char *)buf_u;
   unsigned off = 32 + 4 * count;
   unsigned i;

   memset(buf, 0, buf_size);
   memcpy(buf, "DXBC", 4);
   for (i = 0; i < 16; i++)
      buf[4 + i] = (unsigned char)(0xA0 + i);
   wr16(buf + 20, 1);
   wr16(buf + 22, 0);
   for (i = 0; i < count; i++) {
      wr32(buf + 32 + 4 * i, off);
      wr32(buf + off, fourcc(names[i]));
      wr32(buf + off + 4, sizes[i]);
      memset(buf + off + 8, 0x5A, sizes[i]);
      off += 8 + sizes[i];
   }
   wr32(buf + 24, off);
   wr32(buf + 28, count);
   return off;
}

/* DXC 编出的 cs_6_0 容器的六个部分。 */
static const char *const cs60_names[] = { "SFI0", "ISG1", "OSG1",
                                          "PSV0", "HASH", "DXIL" };
static const unsigned cs60_sizes[] = { 8, 8, 8, 52, 20, 1500 };

/* 计算着色器 6.0 的程序版本：(5 << 16) | (6 << 4) | 0，开发板实测的前 4 字节。 */
#define CS_6_0 0x00050060u
/* 位码 1476 字节，程序共 1500 字节（375 个双字）。 */
#define BITCODE_SIZE 1476u

static UINT code[2048];

/* 第 i 个部分在容器里的偏移（偏移表从第 32 字节起）。 */
static unsigned
part_offset(const UINT *c, unsigned i)
{
   unsigned v;

   memcpy(&v, (const unsigned char *)c + 32 + 4 * i, sizeof(v));
   return v;
}

/* ---- 1. 代码解析 ---------------------------------------------------------- */

static void
case_code_info(void)
{
   struct d3d12_shader_code_info info;
   const char *reason;
   unsigned total;
   unsigned i;

   /* DXIL 程序：程序头的各字段、长度、位码魔数，前 64 字节原样留下。 */
   total = build_dxil(code, sizeof(code), CS_6_0, BITCODE_SIZE);
   CHECK(total == 1500);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.kind == D3D12_SHADER_CODE_DXIL);
   CHECK(info.problem == NULL);
   CHECK(info.program_version == CS_6_0);
   CHECK(info.size_in_dwords == 375 && info.size == 1500);
   CHECK(info.dxil_version == 0x100);
   CHECK(info.bitcode_offset == 16 && info.bitcode_size == BITCODE_SIZE);
   CHECK(info.bitcode_magic_ok == 1);
   CHECK(info.head_bytes == 64);
   CHECK(memcmp(info.head, code, 64) == 0);
   CHECK(d3d12_shader_code_dump_size(&info, &reason) == 1500 && reason == NULL);

   /* 可读字节不够 64：前几字节照留，长度超出可读范围。 */
   d3d12_shader_code_read_info(code, 40, &info);
   CHECK(info.kind == D3D12_SHADER_CODE_DXIL);
   CHECK(info.head_bytes == 40);
   CHECK(info.problem != NULL && strstr(info.problem, "readable") != NULL);
   CHECK(d3d12_shader_code_dump_size(&info, &reason) == 0 && reason != NULL);

   /* 'DXIL' 在第 3 个双字，但程序头不全（可读 20 字节）。 */
   d3d12_shader_code_read_info(code, 20, &info);
   CHECK(info.kind == D3D12_SHADER_CODE_DXIL);
   CHECK(info.problem != NULL && strstr(info.problem, "header not readable"));

   /* 长度小于 24 字节的程序头。 */
   wr32((unsigned char *)code + 4, 5);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem != NULL && strstr(info.problem, "smaller") != NULL);

   /* 位码越过程序末尾。 */
   build_dxil(code, sizeof(code), CS_6_0, BITCODE_SIZE);
   wr32((unsigned char *)code + 20, BITCODE_SIZE + 4);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem != NULL && strstr(info.problem, "bitcode outside"));

   /* 位码魔数不对：合法，只把魔数记为不对。 */
   build_dxil(code, sizeof(code), CS_6_0, BITCODE_SIZE);
   ((unsigned char *)code)[24] = 'X';
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem == NULL && info.bitcode_magic_ok == 0);

   /* DXBC 容器：版本、总大小与部分表。 */
   total = build_container(code, sizeof(code), cs60_names, cs60_sizes, 6);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.kind == D3D12_SHADER_CODE_DXBC);
   CHECK(info.problem == NULL);
   CHECK(info.version_major == 1 && info.version_minor == 0);
   CHECK(info.size == total && total == 1700);
   CHECK(info.part_count == 6 && info.parts_listed == 6);
   for (i = 0; i < 6; i++) {
      CHECK(info.parts[i].fourcc == fourcc(cs60_names[i]));
      CHECK(info.parts[i].size == cs60_sizes[i]);
   }
   CHECK(d3d12_shader_code_dump_size(&info, &reason) == 1700 && reason == NULL);

   /* DXBC 的总大小超出可读范围。 */
   d3d12_shader_code_read_info(code, 1000, &info);
   CHECK(info.problem != NULL && strstr(info.problem, "readable") != NULL);

   /* DXBC 的总大小小于头、超过 64 MiB、偏移表越界、部分头越界、部分数据越界。 */
   wr32((unsigned char *)code + 24, 31);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem != NULL && strstr(info.problem, "smaller") != NULL);
   wr32((unsigned char *)code + 24, D3D12_TRACE_CONTAINER_MAX + 1);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem != NULL && strstr(info.problem, "64 MiB") != NULL);
   build_container(code, sizeof(code), cs60_names, cs60_sizes, 6);
   wr32((unsigned char *)code + 28, (total - 32) / 4 + 1);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem != NULL && strstr(info.problem, "offset table") != NULL);
   build_container(code, sizeof(code), cs60_names, cs60_sizes, 6);
   wr32((unsigned char *)code + 32 + 4 * 2, total);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem != NULL && strstr(info.problem, "header outside") != NULL);
   CHECK(info.parts_listed == 2);
   build_container(code, sizeof(code), cs60_names, cs60_sizes, 6);
   wr32((unsigned char *)code + part_offset(code, 5) + 4, 1501);
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.problem != NULL && strstr(info.problem, "data exceeds") != NULL);
   CHECK(info.parts_listed == 6 && info.parts[5].size == 1501);

   /* pShaderCode 为空。 */
   d3d12_shader_code_read_info(NULL, 0, &info);
   CHECK(info.kind == D3D12_SHADER_CODE_NULL);
   CHECK(d3d12_shader_code_dump_size(&info, &reason) == 0 && reason != NULL);

   /* 两种头都不是（D3D10 起的令牌化程序：版本双字 cs_5_0、长度双字）：按固定
    * 4 KiB 落盘，可读不足时落盘可读的部分。 */
   memset(code, 0, sizeof(code));
   code[0] = 0x00050050u;
   code[1] = 100;
   d3d12_shader_code_read_info(code, sizeof(code), &info);
   CHECK(info.kind == D3D12_SHADER_CODE_UNKNOWN);
   CHECK(info.problem != NULL && strstr(info.problem, "neither") != NULL);
   CHECK(info.head_bytes == 64);
   CHECK(d3d12_shader_code_dump_size(&info, &reason) == 4096);
   CHECK(reason == info.problem);
   d3d12_shader_code_read_info(code, 2048, &info);
   CHECK(d3d12_shader_code_dump_size(&info, &reason) == 2048);
   d3d12_shader_code_read_info(code, 8, &info);
   CHECK(info.problem != NULL && strstr(info.problem, "fewer than 12"));
   CHECK(info.head_bytes == 8);

   /* 按长度落盘的上限：DXIL 程序 2 MiB 不落盘。 */
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_SHADER_CODE_DXIL;
   info.size = 2u * 1024u * 1024u;
   CHECK(d3d12_shader_code_dump_size(&info, &reason) == 0);
   CHECK(reason != NULL && strstr(reason, "1 MiB") != NULL);
}

/* ---- 2. FourCC 文本与十六进制的一行 --------------------------------------- */

static void
case_text_helpers(void)
{
   static const unsigned char bytes[16] = {
      0x60, 0x00, 0x05, 0x00, 0x77, 0x01, 0x00, 0x00,
      0x44, 0x58, 0x49, 0x4c, 0x00, 0x01, 0x0f, 0xff,
   };
   char text[16];
   char line[80];

   d3d12_trace_fourcc_text(fourcc("DXBC"), text, sizeof(text));
   CHECK(strcmp(text, "DXBC") == 0);
   d3d12_trace_fourcc_text(CS_6_0, text, sizeof(text));
   CHECK(strcmp(text, "0x00050060") == 0);

   CHECK(d3d12_trace_hex_line(line, sizeof(line), 0x10, bytes, 16) ==
         9 + 48 + 1);
   CHECK(strcmp(line, "00000010: 60 00 05 00 77 01 00 00 44 58 49 4c 00 01 "
                      "0f ff\n") == 0);
   CHECK(d3d12_trace_hex_line(line, sizeof(line), 0x5d0, bytes, 3) ==
         9 + 9 + 1);
   CHECK(strcmp(line, "000005d0: 60 00 05\n") == 0);
   CHECK(d3d12_trace_hex_line(line, sizeof(line), 0, bytes, 17) == 0);
   CHECK(line[0] == '\0');
   CHECK(d3d12_trace_hex_line(line, 13, 0, bytes, 1) == 0); /* 要 14 字节 */
   CHECK(d3d12_trace_hex_line(line, 14, 0, bytes, 1) == 13);
}

/* ---- 3. 三种行 ------------------------------------------------------------ */

static D3D12DDIARG_STAGE_IO_SIGNATURES board_sig; /* 开发板两份签名都是 0 项 */

/* 开发板那一类计算着色器的参数。IOSignatures 指向本文件里的一份空签名（开发板的
 * 指针值不能解引用）。 */
static D3D12DDIARG_CREATE_SHADER_0026
board_shader_args(void)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;

   memset(&args, 0, sizeof(args));
   args.hRootSignature.pDrvPrivate = BOARD_ROOT_SIGNATURE;
   args.pShaderCode = code;
   args.IOSignatures.Standard = &board_sig;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   return args;
}

/* 开发板那一类计算 PSO 的参数。 */
static D3D12DDIARG_CREATE_PIPELINE_STATE_0099
board_pso_args(void)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 pso;

   memset(&pso, 0, sizeof(pso));
   pso.hComputeShader.pDrvPrivate = BOARD_SHADER;
   pso.hRootSignature.pDrvPrivate = BOARD_ROOT_SIGNATURE;
   pso.SampleMask = 0xffffffffu;
   pso.SampleDesc.Count = 1;
   pso.NodeMask = 1;
   return pso;
}

/* 十六进制文本，同 first64 的写法。 */
static void
hex_text(const unsigned char *b, unsigned n, char *out)
{
   unsigned i;

   out[0] = '\0';
   for (i = 0; i < n; i++)
      snprintf(out + strlen(out), 4, i == 0 ? "%02x" : " %02x", b[i]);
}

static int
ends_with_dots(const char *s)
{
   size_t len = strlen(s);

   return len >= 3 && strcmp(s + len - 3, "...") == 0;
}

static void
case_lines(void)
{
   static struct lines l;
   static char expect[D3D12_LOG_BODY_MAX + 1];
   char first64[3 * 64 + 1];
   char long_member[401];
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 pso;
   D3D12DDI_HSHADER hshader;
   D3D12DDI_HPIPELINESTATE hpso;
   D3D12DDI_HRTPIPELINESTATE hrtpso;
   int i;

   build_dxil(code, sizeof(code), CS_6_0, BITCODE_SIZE);
   args = board_shader_args();
   hshader.pDrvPrivate = BOARD_SHADER;
   hex_text((const unsigned char *)code, 64, first64);

   /* 着色器行逐字核对：一行装得下。 */
   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, "pfnCreateComputeShader", 1,
                            BOARD_DEVICE, &args, sizeof(code), &hshader,
                            "no error reported");
   snprintf(expect, sizeof(expect),
            "ddi trace: device core pfnCreateComputeShader: call 1 "
            "device=%p hShader=%p hRootSignature=%p pShaderCode=%p "
            "Flags=0x0 LibraryReference.hLibrary=NULL PipelineIndex=0 "
            "ShaderCodeHash=29a4312707fb6d52260225ae95006af0 "
            "IOSignatures=%p in=0 out=0 code=DXIL program "
            "program=cs_6_0 (0x00050060) size=1500 (375 dwords) "
            "dxil_version=0x100 bitcode_offset=16 bitcode_size=1476 "
            "bitcode_magic=BC C0DE first64=%s -> no error reported",
            BOARD_DEVICE, BOARD_SHADER, BOARD_ROOT_SIGNATURE, (void *)code,
            (void *)&board_sig, first64);
   CHECK(l.n == 1);
   CHECK(strcmp(l.line[0], expect) == 0);
   if (strcmp(l.line[0], expect) != 0)
      fprintf(stderr, "got:    %s\nexpect: %s\n", l.line[0], expect);
   CHECK(strstr(l.line[0], "first64=60 00 05 00 77 01 00 00 44 58 49 4c 00 01 "
                           "00 00 10 00 00 00 c4 05 00 00 42 43 c0 de") != NULL);

   /* 开头很长（400 字节的成员名）：在段的边界换续行，每行不超过正文预算，
    * 不截断，每段只出现一次。 */
   memset(long_member, 'M', sizeof(long_member) - 1);
   long_member[sizeof(long_member) - 1] = '\0';
   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, long_member, 2, BOARD_DEVICE,
                            &args, sizeof(code), &hshader, "return 64");
   CHECK(l.n >= 2);
   snprintf(expect, sizeof(expect),
            "ddi trace: device core %s: call 2 (continued):",
            long_member);
   for (i = 0; i < l.n && i < (int)N_ELEMENTS(l.line); i++) {
      CHECK(strlen(l.line[i]) < D3D12_LOG_BODY_MAX);
      CHECK(!ends_with_dots(l.line[i]));
      if (i > 0)
         CHECK(strncmp(l.line[i], expect, strlen(expect)) == 0);
   }
   {
      static const char *const segs[] = {
         " device=", " hShader=", " ShaderCodeHash=", " IOSignatures=",
         " code=DXIL program", " program=cs_6_0", " first64=",
         " -> return 64",
      };
      size_t s;

      for (s = 0; s < N_ELEMENTS(segs); s++) {
         int hits = 0;

         for (i = 0; i < l.n && i < (int)N_ELEMENTS(l.line); i++)
            hits += strstr(l.line[i], segs[s]) != NULL;
         CHECK(hits == 1);
      }
   }

   /* pShaderCode 为空、参数为空、两种头都不是。 */
   args.pShaderCode = NULL;
   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, "pfnCreateComputeShader", 1,
                            BOARD_DEVICE, &args, 0, &hshader, NULL);
   CHECK(l.n == 1 && strstr(l.line[0], "pShaderCode=NULL") != NULL);
   CHECK(strstr(l.line[0], "(pShaderCode is NULL)") != NULL);
   CHECK(strstr(l.line[0], " code=") == NULL);
   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, "pfnCreateComputeShader", 1,
                            BOARD_DEVICE, NULL, 0, &hshader, NULL);
   CHECK(l.n == 1 && strstr(l.line[0], " pArgs=NULL") != NULL);
   memset(code, 0, sizeof(code));
   code[0] = 0x00050050u;
   code[1] = 100;
   args = board_shader_args();
   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, "pfnCalcPrivateShaderSize", 3,
                            BOARD_DEVICE, &args, sizeof(code), NULL,
                            "return 64");
   CHECK(l.n == 1);
   CHECK(strstr(l.line[0], " code=unknown first64=50 00 05 00 64 00 00 00 "
                           "00 00") != NULL);
   CHECK(strstr(l.line[0], "(neither a DXBC container nor a DXIL program "
                           "header) -> return 64") != NULL);
   CHECK(strstr(l.line[0], "hShader=") == NULL);

   /* DXBC 容器：部分表，不写前 64 字节。 */
   build_container(code, sizeof(code), cs60_names, cs60_sizes, 6);
   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, "pfnCalcPrivateShaderSize", 4,
                            BOARD_DEVICE, &args, sizeof(code), NULL, NULL);
   CHECK(l.n == 1);
   CHECK(strstr(l.line[0], " code=DXBC container version=1.0 size=1700 "
                           "parts=6 SFI0:8,ISG1:8,OSG1:8,PSV0:52,HASH:20,"
                           "DXIL:1500") != NULL);
   CHECK(strstr(l.line[0], "first64=") == NULL);

   /* 计算 PSO 行逐字核对（开发板的取值）。 */
   pso = board_pso_args();
   hpso.pDrvPrivate = BOARD_PSO;
   hrtpso.handle = BOARD_RT_PSO;
   memset(&l, 0, sizeof(l));
   d3d12_trace_pso_lines(lines_emit, &l, "pfnCreatePipelineState", 1,
                         BOARD_DEVICE, &pso, &hpso, &hrtpso,
                         "return E_NOTIMPL (0x80004001)");
   snprintf(expect, sizeof(expect),
            "ddi trace: device core pfnCreatePipelineState: call 1 "
            "device=%p hPipelineState=%p hRTPipelineState=%p "
            "hComputeShader=%p hVertexShader=NULL hPixelShader=NULL "
            "hDomainShader=NULL hHullShader=NULL hGeometryShader=NULL "
            "hRootSignature=%p hBlendState=NULL SampleMask=0xffffffff "
            "hRasterizerState=NULL hDepthStencilState=NULL hElementLayout=NULL "
            "IBStripCutValue=0 PrimitiveTopologyType=0 NumRenderTargets=0 "
            "RTVFormats=0,0,0,0,0,0,0,0 DSVFormat=0 SampleDesc=1/0 NodeMask=0x1 "
            "LibraryReference.hLibrary=NULL PipelineIndex=0 ViewInstanceCount=0 "
            "pViewInstanceLocations=NULL ViewInstancingFlags=0x0 "
            "hMeshShader=NULL hAmplificationShader=NULL Flags=0x0 "
            "-> return E_NOTIMPL (0x80004001)",
            BOARD_DEVICE, BOARD_PSO, BOARD_RT_PSO, BOARD_SHADER,
            BOARD_ROOT_SIGNATURE);
   CHECK(l.n == 1 && strcmp(l.line[0], expect) == 0);
   if (strcmp(l.line[0], expect) != 0)
      fprintf(stderr, "got:    %s\nexpect: %s\n", l.line[0], expect);

   /* 图形 PSO 的句柄全不为空：不截断（装不下时换续行）。 */
   {
      UINT_PTR base = (UINT_PTR)0x00007FF712345670ull;
      unsigned k;

      pso.hVertexShader.pDrvPrivate = (void *)(base + 1);
      pso.hPixelShader.pDrvPrivate = (void *)(base + 2);
      pso.hDomainShader.pDrvPrivate = (void *)(base + 3);
      pso.hHullShader.pDrvPrivate = (void *)(base + 4);
      pso.hGeometryShader.pDrvPrivate = (void *)(base + 5);
      pso.hBlendState.pDrvPrivate = (void *)(base + 6);
      pso.hRasterizerState.pDrvPrivate = (void *)(base + 7);
      pso.hDepthStencilState.pDrvPrivate = (void *)(base + 8);
      pso.hElementLayout.pDrvPrivate = (void *)(base + 9);
      pso.LibraryReference.hLibrary.pDrvPrivate = (void *)(base + 10);
      pso.ViewInstancingDesc.pViewInstanceLocations =
         (const D3D12DDI_VIEW_INSTANCE_LOCATION *)(base + 11);
      pso.hMeshShader.pDrvPrivate = (void *)(base + 12);
      pso.hAmplificationShader.pDrvPrivate = (void *)(base + 13);
      pso.NumRenderTargets = 8;
      for (k = 0; k < 8; k++)
         pso.RTVFormats[k] = DXGI_FORMAT_R32G32B32A32_FLOAT;
      pso.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
      pso.SampleDesc.Count = 4;
      pso.SampleDesc.Quality = 0xffffffffu;
      pso.ViewInstancingDesc.ViewInstanceCount = 4;
      pso.Flags = (D3D12DDI_PIPELINE_STATE_FLAGS)0xc;
      memset(&l, 0, sizeof(l));
      d3d12_trace_pso_lines(lines_emit, &l, "pfnCalcPrivatePipelineStateSize",
                            8, BOARD_DEVICE, &pso, &hpso, &hrtpso,
                            "return 64");
      CHECK(l.n >= 1);
      for (i = 0; i < l.n && i < (int)N_ELEMENTS(l.line); i++) {
         CHECK(strlen(l.line[i]) < D3D12_LOG_BODY_MAX);
         CHECK(!ends_with_dots(l.line[i]));
      }
      CHECK(strstr(l.line[l.n - 1], " Flags=0xc -> return 64") != NULL);
   }

   /* 销毁行。 */
   memset(&l, 0, sizeof(l));
   d3d12_trace_destroy_lines(lines_emit, &l, "pfnDestroyShader", 3,
                             BOARD_DEVICE, "hShader", BOARD_SHADER);
   snprintf(expect, sizeof(expect),
            "ddi trace: device core pfnDestroyShader: call 3 "
            "device=%p hShader=%p",
            BOARD_DEVICE, BOARD_SHADER);
   CHECK(l.n == 1 && strcmp(l.line[0], expect) == 0);
}

/* ---- 4. 签名条目 ----------------------------------------------------------- */

/* 开发板实测的内部顶点着色器：没有输入，一个 SV_Position 输出（系统值 1、寄存器
 * 0、掩码 0xf、分量类型 3、最小精度缺省 0）。参数行逐条写出这一条，没有输入条目
 * 时不写 in[。 */
static void
case_signature_entries(void)
{
   static struct lines l;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 input_entry;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 output_entry;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_SHADER_0026 args;

   build_dxil(code, sizeof(code), 0x00010060u, 1040);
   memset(&output_entry, 0, sizeof(output_entry));
   output_entry.SystemValue = (D3D10_SB_NAME)1;
   output_entry.Register = 0;
   output_entry.Mask = 0x0f;
   output_entry.RegisterComponentType = (D3D10_SB_REGISTER_COMPONENT_TYPE)3;
   output_entry.MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = NULL;
   sig.NumInputSignatureEntries = 0;
   sig.pOutputSignature = &output_entry;
   sig.NumOutputSignatureEntries = 1;
   args = board_shader_args();
   args.IOSignatures.Standard = &sig;

   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, "pfnCreateVertexShader", 1,
                            BOARD_DEVICE, &args, sizeof(code), NULL, NULL);
   CHECK(l.n >= 1);
   CHECK(strstr(l.line[0], " out[0]=SystemValue=1 Register=0 Mask=0xf "
                           "RegisterComponentType=3 MinPrecision=0") != NULL);
   CHECK(strstr(l.line[0], " in[") == NULL);
   CHECK(strstr(l.line[0], " in=0 out=1 ") != NULL);

   /* 一组输入签名：设想的取值，核对每个字段按名称写出。 */
   memset(&input_entry, 0, sizeof(input_entry));
   input_entry.Register = 1;
   input_entry.Mask = 0x7;
   input_entry.RegisterComponentType = (D3D10_SB_REGISTER_COMPONENT_TYPE)3;
   sig.pInputSignature = &input_entry;
   sig.NumInputSignatureEntries = 1;
   memset(&l, 0, sizeof(l));
   d3d12_trace_shader_lines(lines_emit, &l, "pfnCreateVertexShader", 2,
                            BOARD_DEVICE, &args, sizeof(code), NULL, NULL);
   CHECK(l.n >= 1);
   CHECK(strstr(l.line[0], " in[0]=SystemValue=0 Register=1 Mask=0x7 "
                           "RegisterComponentType=3 MinPrecision=0") != NULL);
   CHECK(strstr(l.line[0], " out[0]=SystemValue=1") != NULL);

   /* 项数超出可读范围：一页可读，一条条目放在页尾，下一页不可访问。给定 3 项，
    * 只读可读范围内的 1 条，其余写一段说明，不越界读。 */
   {
      unsigned char *page = (unsigned char *)VirtualAlloc(
         NULL, 8192, MEM_RESERVE, PAGE_NOACCESS);
      D3D12DDIARG_SIGNATURE_ENTRY_0012 *last;

      CHECK(page != NULL);
      if (page != NULL) {
         CHECK(VirtualAlloc(page, 4096, MEM_COMMIT, PAGE_READWRITE) == page);
         last = (D3D12DDIARG_SIGNATURE_ENTRY_0012 *)(
            page + 4096 - sizeof(*last));
         memcpy(last, &output_entry, sizeof(*last));
         memset(&sig, 0, sizeof(sig));
         sig.pInputSignature = NULL;
         sig.NumInputSignatureEntries = 0;
         sig.pOutputSignature = last;
         sig.NumOutputSignatureEntries = 3;
         memset(&l, 0, sizeof(l));
         d3d12_trace_shader_lines(lines_emit, &l, "pfnCreateVertexShader", 3,
                                  BOARD_DEVICE, &args, sizeof(code), NULL,
                                  NULL);
         CHECK(l.n >= 1);
         CHECK(strstr(l.line[0], " out[0]=SystemValue=1") != NULL);
         CHECK(strstr(l.line[0], " out[1]=") == NULL);
         CHECK(strstr(l.line[0], " IOSignatures out: given=3 readable=1 "
                                 "entries at ") != NULL);
         VirtualFree(page, 0, MEM_RELEASE);
      }
   }
}

/* ---- 5. 可读字节数 -------------------------------------------------------- */

static void
case_readable(void)
{
   unsigned char *p = (unsigned char *)VirtualAlloc(NULL, 8192, MEM_RESERVE,
                                                    PAGE_NOACCESS);

   CHECK(p != NULL);
   if (p == NULL)
      return;
   CHECK(VirtualAlloc(p, 4096, MEM_COMMIT, PAGE_READWRITE) == p);
   CHECK(d3d12_trace_readable_bytes(p, 8192) == 4096);
   CHECK(d3d12_trace_readable_bytes(p + 2048, 8192) == 2048);
   CHECK(d3d12_trace_readable_bytes(p, 100) == 100);
   CHECK(d3d12_trace_readable_bytes(p + 4096, 16) == 0);
   CHECK(d3d12_trace_readable_bytes(NULL, 16) == 0);
   CHECK(d3d12_trace_readable_bytes(code, sizeof(code)) == sizeof(code));
   VirtualFree(p, 0, MEM_RELEASE);
}

/* ---- 6. 程序版本的文本 ---------------------------------------------------- */

static void
case_program_text(void)
{
   char text[16];

   d3d12_trace_program_text(CS_6_0, text, sizeof(text));
   CHECK(strcmp(text, "cs_6_0") == 0);
   d3d12_trace_program_text(0x00010051u, text, sizeof(text));
   CHECK(strcmp(text, "vs_5_1") == 0);
   d3d12_trace_program_text(0x000d0060u, text, sizeof(text));
   CHECK(strcmp(text, "kind13_6_0") == 0);
   d3d12_trace_program_text(0x00000000u, text, sizeof(text));
   CHECK(strcmp(text, "ps_0_0") == 0);
}

/* ---- 7. 参数日志：详细开关与前 8 次调用 ----------------------------------- */

/* 详细开关打开时写参数全文（字段次序与措辞与未接入后端时相同，开头是 ddi trace），
 * 每项前 8 次写全文；关闭时一行也不写，但计数照记（汇总行照旧）。 */
static void
case_param_lines(void)
{
   char want[512];
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HSHADER hshader;
   int i;

   /* 环境变量 RK_D3D12_VERBOSE 恰为 "1" 时详细开关打开。 */
   CHECK(_putenv("RK_D3D12_VERBOSE=1") == 0);
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_reset();

   build_dxil(code, sizeof(code), CS_6_0, BITCODE_SIZE);
   args = board_shader_args();
   hshader.pDrvPrivate = BOARD_SHADER;
   for (i = 0; i < 10; i++)
      d3d12_trace_shader_call("pfnCreateComputeShader", BOARD_DEVICE, &args,
                              sizeof(code), &hshader, NULL);
   CHECK(sink_count("ddi trace: device core pfnCreateComputeShader: call ") ==
         8);
   CHECK(sink_count("pfnCreateComputeShader: call 8 ") == 1);
   CHECK(sink_count("pfnCreateComputeShader: call 9 ") == 0);
   CHECK(!sink_contains("ddi stub"));
   CHECK(!sink_contains("not implemented"));
   /* 开发板的字段与取值逐段核对（字段次序与未接入后端时相同）。 */
   snprintf(want, sizeof(want),
            "Flags=0x0 LibraryReference.hLibrary=NULL PipelineIndex=0 "
            "ShaderCodeHash=29a4312707fb6d52260225ae95006af0 "
            "IOSignatures=%p in=0 out=0",
            (void *)&board_sig);
   CHECK(sink_contains(want));
   CHECK(sink_contains("code=DXIL program program=cs_6_0 (0x00050060) "
                       "size=1500 (375 dwords) dxil_version=0x100 "
                       "bitcode_offset=16 bitcode_size=1476 "
                       "bitcode_magic=BC C0DE"));
   d3d12_log_summary("CloseAdapter");
   CHECK(sink_contains("ddi_trace:pfnCreateComputeShader x10"));

   /* CalcPrivate 与销毁两项的返回值说明。 */
   sink_reset();
   d3d12_trace_shader_call("pfnCalcPrivateShaderSize", BOARD_DEVICE, &args,
                           sizeof(code), NULL, "return 904");
   CHECK(sink_contains("ddi trace: device core pfnCalcPrivateShaderSize: "
                       "call 1 "));
   CHECK(sink_contains(" -> return 904"));
   sink_reset();
   d3d12_trace_destroy_call("pfnDestroyShader", BOARD_DEVICE, "hShader",
                            BOARD_SHADER);
   snprintf(want, sizeof(want),
            "ddi trace: device core pfnDestroyShader: call 1 device=%p "
            "hShader=%p", BOARD_DEVICE, BOARD_SHADER);
   CHECK(sink_contains(want));

   /* 详细开关关闭：参数行不写（日志模块自己可能写开关变化行），计数照记。 */
   CHECK(_putenv("RK_D3D12_VERBOSE=0") == 0);
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_trace_shader_call("pfnCreateComputeShader", BOARD_DEVICE, &args,
                           sizeof(code), &hshader, NULL);
   CHECK(!sink_contains("ddi trace:"));
   d3d12_log_summary("CloseAdapter");
   CHECK(!sink_contains("ddi_trace:pfnCreateComputeShader"));

   /* 清掉环境变量，后面的用例按缺省（关闭）运行。 */
   CHECK(_putenv("RK_D3D12_VERBOSE=") == 0);
   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
}

int
main(void)
{
   case_code_info();
   case_text_helpers();
   case_lines();
   case_signature_entries();
   case_readable();
   case_program_text();
   case_param_lines();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
   printf("d3d12_pipeline_trace_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
