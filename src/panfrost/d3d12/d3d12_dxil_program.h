/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXIL 程序头的纯函数（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-container/）。
 *
 * 从 pShaderCode 与可读字节数读出类型、着色器模型、DXIL 版本、位码的位置与
 * 长度，并复制运行时给出的 16 字节哈希。头文件内 static inline，不分配内存，
 * 不写日志。长度与容器部分表复用 d3d12_shader_code_read_info。
 *
 * 位码指针指向调用方的缓冲：直接传入的程序，或容器里 DXIL 部分的数据。调用方
 * 须保持该缓冲，直到不再使用这个指针。哈希是复制的 16 字节，不依赖该缓冲。
 * bytecode 为 DXBC 时 token 指向令牌流（直接传入的，或容器里 SHEX/SHDR 部分
 * 的数据），bitcode 不用；令牌流的核对在 d3d12_dxbc_program.h。
 *
 * 计算入口把 entry_kind 设为 D3D12_DXIL_SHADER_COMPUTE（5）。类型与入口不同、
 * DXIL 程序的着色器模型低 16 位不在 0x0060～0x0069（6.0～6.9）、位码不是
 * BC C0DE 时拒绝。DXBC 的令牌流只核类型与入口（主版本、种类与长度由
 * d3d12_dxbc_program.h 核对）。原因串在 out->reason，对象是 shader code，并写出
 * 字段与取值。成功时 out->reason 为 NULL。
 *
 * 另有一组上限判定的纯函数 d3d12_dxil_program_check_limits：工作组三个维度、
 * 三个维度的乘积与共享内存各有一项上限，取 D3D12 与 PanVK 中较严的一份。超限
 * 时写原因串，对象是 compute shader limits，并写出越限的字段、取值与上限。
 *
 * 文档：D12-DXIL-CONT
 */

#ifndef D3D12_DXIL_PROGRAM_H
#define D3D12_DXIL_PROGRAM_H

#include "d3d12_dxbc_program.h"
#include "d3d12_pipeline_trace.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 程序版本高 16 位的类型。数值与 D3D10_SB_TOKENIZED_PROGRAM_TYPE 相同：
 * 0 像素、1 顶点、2 几何、3 外壳、4 域、5 计算、13 网格、14 放大。
 * 6 到 12 是光线追踪状态对象用的类型，本函数不单列。 */
enum d3d12_dxil_shader_kind {
   D3D12_DXIL_SHADER_PIXEL = 0,
   D3D12_DXIL_SHADER_VERTEX = 1,
   D3D12_DXIL_SHADER_GEOMETRY = 2,
   D3D12_DXIL_SHADER_HULL = 3,
   D3D12_DXIL_SHADER_DOMAIN = 4,
   D3D12_DXIL_SHADER_COMPUTE = 5,
   D3D12_DXIL_SHADER_MESH = 13,
   D3D12_DXIL_SHADER_AMPLIFICATION = 14,
};

/* D3D12DDI_SHADERCACHE_HASH 的字节数。 */
#define D3D12_DXIL_SHADER_HASH_BYTES 16

/* 着色器模型 6.0 在程序版本低 16 位的编码：(6 << 4) | 0。 */
#define D3D12_DXIL_SHADER_MODEL_6_0 0x0060u

/* 放行的最高一档：(6 << 4) | 9，即 6.9。
 *
 * 上限等于判定函数能给出的最高一档（d3d12_sm_rules.h）。运行时只放行不高于驱动
 * 报出档位的着色器：管线状态与着色器创建两侧按设备上报的着色器模型拒绝更高的
 * 程序；这里的上限防的是越过运行时的调用，按编译期能表达的语法处理到最高档。
 * 6.6～6.8 各级的语法都在逐项核对里处理——[WaveSize] 的要求在翻译之后的波大小
 * 核对里判，64 位原子按 bufferInt64Atomics 编出，计算导数、四元组表决与扩展的
 * 比较采样由翻译库按能力编译。6.9 一级同理：原生向量经原始缓冲的
 * rawBufferVectorLoad/Store 进出，16 位特殊值判断按原生 16 位选项编出，两项都由
 * 翻译库处理；八分量以上的长向量在翻译库交出的 SPIR-V 里声明能力 5425，
 * 由 PanVK 一侧的着色器能力核对拒绝。在程序头上整份丢弃只能得到一条与真实原因
 * 无关的拒绝。
 *
 * 上限与能力回答的着色器模型是同一处事实的两端：上限改了要同改能力回答与波
 * 大小核对，否则两边说的档位对不上。 */
#define D3D12_DXIL_SHADER_MODEL_6_9 0x0069u

/* 原因串上限。调用方读取 out->reason，不另行分配。 */
#define D3D12_DXIL_PROGRAM_REASON_MAX 384

/* 读出的程序。reason 为 NULL 表示接受；否则指向 reason_text。 */
struct d3d12_dxil_program {
   unsigned kind;             /* 程序版本高 16 位 */
   unsigned model_major;      /* 位 7:4 */
   unsigned model_minor;      /* 位 3:0 */
   unsigned program_version;  /* 程序头第 1 个双字 */
   unsigned dxil_version;     /* 程序头的 DXIL 版本，不参与拒绝；DXBC 时为 0 */
   enum d3d12_dxbc_bytecode bytecode; /* 字节码种类：DXIL 或 DXBC */
   const unsigned char *token;        /* bytecode 为 DXBC 时的令牌流；DXIL 时为 NULL */
   unsigned token_size;               /* 令牌流的字节数；DXIL 时为 0 */
   const unsigned char *bitcode;      /* bytecode 为 DXIL 时的位码；DXBC 时为 NULL */
   unsigned bitcode_size;
   unsigned bitcode_offset;   /* 从位码头起算，位码头在程序的第 8 字节 */
   unsigned char hash[D3D12_DXIL_SHADER_HASH_BYTES];
   char reason_text[D3D12_DXIL_PROGRAM_REASON_MAX];
   const char *reason;
};

static inline const char *
d3d12_dxil_program_fail(struct d3d12_dxil_program *out, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason_text, sizeof(out->reason_text), fmt, ap);
   va_end(ap);
   out->reason_text[sizeof(out->reason_text) - 1] = '\0';
   out->reason = out->reason_text;
   return out->reason;
}

/* 容器已由 d3d12_shader_code_read_info 接受时，找出第一个 DXIL 部分的数据。
 * 找到返回 1。没有该部分返回 0。 */
static inline int
d3d12_dxil_find_part(const unsigned char *container,
                     const struct d3d12_shader_code_info *info,
                     const unsigned char **payload, unsigned *payload_size)
{
   unsigned i;

   for (i = 0; i < info->part_count; i++) {
      unsigned off;
      unsigned fourcc;
      unsigned size;

      memcpy(&off, container + D3D12_DXBC_HEADER_SIZE + 4u * i, sizeof(off));
      memcpy(&fourcc, container + off, sizeof(fourcc));
      memcpy(&size, container + off + 4u, sizeof(size));
      if (fourcc == D3D12_DXIL_FOURCC) {
         *payload = container + off + 8u;
         *payload_size = size;
         return 1;
      }
   }
   return 0;
}

static inline void
d3d12_dxil_program_take(struct d3d12_dxil_program *out,
                        const unsigned char *program,
                        const struct d3d12_shader_code_info *info)
{
   out->program_version = info->program_version;
   out->kind = info->program_version >> 16;
   out->model_major = (info->program_version >> 4) & 0xfu;
   out->model_minor = info->program_version & 0xfu;
   out->dxil_version = info->dxil_version;
   out->bitcode_offset = info->bitcode_offset;
   out->bitcode_size = info->bitcode_size;
   out->bitcode = program + D3D12_DXIL_BITCODE_HEADER_OFFSET + info->bitcode_offset;
}

static inline const char *
d3d12_dxil_program_reject_header(struct d3d12_dxil_program *out,
                                 const struct d3d12_shader_code_info *info)
{
   const char *problem = info->problem != NULL ? info->problem
                                               : "program header is not DXIL";

   return d3d12_dxil_program_fail(
      out,
      "shader code: %s, readable=%llu, program_version=0x%08x, "
      "size_in_dwords=%u, size=%u",
      problem, (unsigned long long)info->avail, info->program_version,
      info->size_in_dwords, info->size);
}

/* 可读范围够长，但既不是容器也不是 DXIL 程序。按令牌流拒绝。 */
static inline const char *
d3d12_dxil_program_reject_token(struct d3d12_dxil_program *out,
                                const unsigned char *code, size_t avail)
{
   unsigned version = 0;

   if (avail >= 4)
      memcpy(&version, code, sizeof(version));
   return d3d12_dxil_program_fail(
      out,
      "shader code: DXBC token stream only, program_version=0x%08x, readable=%llu",
      version, (unsigned long long)avail);
}

/* 只有令牌流（直接传入，或容器里没有 `DXIL` 部分而只有 `SHEX`/`SHDR` 部分）时
 * 交给 DXBC 的读法。种类与入口的核对在这里做；主版本、种类范围与长度由
 * d3d12_dxbc_program_read 核对。 */
static inline const char *
d3d12_dxil_program_take_dxbc(struct d3d12_dxil_program *out, const void *code,
                             size_t avail, unsigned entry_kind)
{
   struct d3d12_dxbc_program dxbc;
   const char *reason;

   reason = d3d12_dxbc_program_read(code, avail, &dxbc);
   if (reason != NULL)
      return d3d12_dxil_program_fail(out, "%s", reason);
   if (dxbc.bytecode != D3D12_DXBC_BYTECODE_DXBC) {
      /* 本函数只在令牌流的两条分路上调用，DXIL 分类不会走到这里。 */
      return d3d12_dxil_program_fail(
         out, "shader code: the code is a DXIL program, not a DXBC token stream");
   }
   out->bytecode = D3D12_DXBC_BYTECODE_DXBC;
   out->kind = dxbc.kind;
   out->model_major = dxbc.model_major;
   out->model_minor = dxbc.model_minor;
   out->program_version = dxbc.program_version;
   out->token = dxbc.token;
   out->token_size = dxbc.code_size;
   if (out->kind != entry_kind) {
      return d3d12_dxil_program_fail(
         out,
         "shader code: shader kind=%u does not match entry kind=%u, "
         "program_version=0x%08x",
         out->kind, entry_kind, out->program_version);
   }
   out->reason = NULL;
   out->reason_text[0] = '\0';
   return NULL;
}

/* info 已是合法的 DXIL 程序头。按入口、着色器模型与位码魔数决定接受或拒绝。 */
static inline const char *
d3d12_dxil_program_check(struct d3d12_dxil_program *out,
                         const unsigned char *program,
                         const struct d3d12_shader_code_info *info,
                         unsigned entry_kind)
{
   d3d12_dxil_program_take(out, program, info);
   out->bytecode = D3D12_DXBC_BYTECODE_DXIL;
   if (out->kind != entry_kind) {
      return d3d12_dxil_program_fail(
         out,
         "shader code: shader kind=%u does not match entry kind=%u, "
         "program_version=0x%08x",
         out->kind, entry_kind, out->program_version);
   }
   /* 着色器模型只看低 16 位：6.0～6.9 放行，低于 6.0（5.x 的令牌流编码）与高于
    * 6.9 的拒绝。上限见 D3D12_DXIL_SHADER_MODEL_6_9 的注释。 */
   {
      unsigned model = out->program_version & 0xffffu;

      if (model < D3D12_DXIL_SHADER_MODEL_6_0 ||
          model > D3D12_DXIL_SHADER_MODEL_6_9) {
         return d3d12_dxil_program_fail(
            out,
            "shader code: shader model %u.%u (low16=0x%04x) is outside 6.0 to "
            "6.9, program_version=0x%08x",
            out->model_major, out->model_minor, model,
            out->program_version);
      }
   }
   if (!info->bitcode_magic_ok) {
      if (info->bitcode_size >= 4) {
         const unsigned char *bc = out->bitcode;

         return d3d12_dxil_program_fail(
            out,
            "shader code: bitcode magic is not BC C0DE, bitcode_offset=%u, "
            "bitcode_size=%u, first4=%02x %02x %02x %02x",
            info->bitcode_offset, info->bitcode_size, bc[0], bc[1], bc[2],
            bc[3]);
      }
      return d3d12_dxil_program_fail(
         out,
         "shader code: bitcode magic is not BC C0DE, bitcode_offset=%u, "
         "bitcode_size=%u, first4=absent",
         info->bitcode_offset, info->bitcode_size);
   }
   out->reason = NULL;
   out->reason_text[0] = '\0';
   return NULL;
}

/* 读取程序。code 是 pShaderCode，avail 是从它起连续可读的字节数。
 * entry_kind 是入口要求的类型。shader_code_hash 指向 16 字节，是运行时给出的
 * ShaderCodeHash；本函数复制这 16 字节，不从程序里计算哈希。
 * 成功返回 NULL。失败返回 out->reason。out 不可为空。 */
static inline const char *
d3d12_dxil_program_read(const void *code, size_t avail, unsigned entry_kind,
                        const unsigned char *shader_code_hash,
                        struct d3d12_dxil_program *out)
{
   struct d3d12_shader_code_info info;
   const unsigned char *bytes;
   const unsigned char *payload;
   unsigned payload_size;

   memset(out, 0, sizeof(*out));
   if (shader_code_hash != NULL)
      memcpy(out->hash, shader_code_hash, D3D12_DXIL_SHADER_HASH_BYTES);
   if (code == NULL) {
      return d3d12_dxil_program_fail(
         out, "shader code: pShaderCode=NULL, readable=%llu",
         (unsigned long long)avail);
   }
   if (shader_code_hash == NULL)
      return d3d12_dxil_program_fail(out, "shader code: ShaderCodeHash=NULL");

   bytes = (const unsigned char *)code;
   d3d12_shader_code_read_info(bytes, avail, &info);
   if (info.kind == D3D12_SHADER_CODE_DXBC) {
      if (info.problem != NULL)
         return d3d12_dxil_program_reject_header(out, &info);
      if (d3d12_dxil_find_part(bytes, &info, &payload, &payload_size)) {
         d3d12_shader_code_read_info(payload, payload_size, &info);
         bytes = payload;
         if (info.kind == D3D12_SHADER_CODE_UNKNOWN) {
            /* 容器声明了 `DXIL` 部分而其数据不是 DXIL 程序头：只当作令牌流
             * 拒绝，不交给 DXBC 的读法。 */
            if (info.avail >= 12)
               return d3d12_dxil_program_reject_token(out, bytes, info.avail);
            return d3d12_dxil_program_reject_header(out, &info);
         }
         if (info.kind != D3D12_SHADER_CODE_DXIL || info.problem != NULL)
            return d3d12_dxil_program_reject_header(out, &info);
         return d3d12_dxil_program_check(out, bytes, &info, entry_kind);
      }
      /* 容器里没有 `DXIL` 部分：交给 DXBC 的读法——有 `SHEX` 或 `SHDR` 部分
       * 时取其中的令牌流，两种都没有时拒绝。 */
      return d3d12_dxil_program_take_dxbc(out, code, avail, entry_kind);
   }

   if (info.kind == D3D12_SHADER_CODE_UNKNOWN) {
      if (info.avail < 12)
         return d3d12_dxil_program_reject_header(out, &info);
      /* 只有令牌流：交给 DXBC 的读法，不再一律拒绝。可读字节不足 12 时分不出
       * 两种程序头，仍按头不完整拒绝。 */
      return d3d12_dxil_program_take_dxbc(out, code, avail, entry_kind);
   }
   if (info.kind != D3D12_SHADER_CODE_DXIL || info.problem != NULL)
      return d3d12_dxil_program_reject_header(out, &info);
   return d3d12_dxil_program_check(out, bytes, &info, entry_kind);
}

/* 计算阶段的上限。两个来源取较严的一份：
 * - D3D12 的计算上限是每组 1024 个线程，X、Y 各 1024，Z 64
 *   [SDK: um/d3d12.h]；
 * - PanVK（Valhall）的每组线程数取 kmod 的 max_threads_per_wg，G610 为 1024；
 *   共享内存 32768 字节。D3D12 的共享内存是 8192 个双字，同样是 32768 字节
 *   [SDK: um/d3d12.h]。
 * 两个来源在这里相等，因此上限只有一份取值。 */
#define D3D12_DXIL_MAX_WORKGROUP_X 1024u
#define D3D12_DXIL_MAX_WORKGROUP_Y 1024u
#define D3D12_DXIL_MAX_WORKGROUP_Z 64u
#define D3D12_DXIL_MAX_THREADS 1024u
#define D3D12_DXIL_MAX_SHARED_BYTES 32768u

/* 上限判定用的取值与原因。reason 为 NULL 表示接受；超限时指向 reason_text。 */
struct d3d12_dxil_limits {
   unsigned workgroup[3]; /* 三个维度，原样回填 */
   unsigned threads;      /* 三个维度的乘积；超过 32 位时记 0xffffffff */
   unsigned shared_bytes;
   char reason_text[D3D12_DXIL_PROGRAM_REASON_MAX];
   const char *reason;
};

static inline const char *
d3d12_dxil_limits_fail(struct d3d12_dxil_limits *out, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason_text, sizeof(out->reason_text), fmt, ap);
   va_end(ap);
   out->reason_text[sizeof(out->reason_text) - 1] = '\0';
   out->reason = out->reason_text;
   return out->reason;
}

/* 判定计算阶段的上限。三个维度、三个维度的乘积与共享内存逐项比较；乘积在三个
 * 维度各自不超过上限之后才比较，此时乘起来不超过 2^26，但运算仍用 64 位。
 * 共享内存传 0 表示还没有编译结果，只判工作组。成功时 out->reason 为 NULL。 */
static inline const char *
d3d12_dxil_program_check_limits(unsigned workgroup_x, unsigned workgroup_y,
                                unsigned workgroup_z, unsigned shared_bytes,
                                struct d3d12_dxil_limits *out)
{
   unsigned long long threads = (unsigned long long)workgroup_x *
                                (unsigned long long)workgroup_y *
                                (unsigned long long)workgroup_z;

   memset(out, 0, sizeof(*out));
   out->workgroup[0] = workgroup_x;
   out->workgroup[1] = workgroup_y;
   out->workgroup[2] = workgroup_z;
   out->threads = threads > 0xffffffffull ? 0xffffffffu : (unsigned)threads;
   out->shared_bytes = shared_bytes;

   if (workgroup_x > D3D12_DXIL_MAX_WORKGROUP_X) {
      return d3d12_dxil_limits_fail(
         out,
         "compute shader limits: workgroup x=%u exceeds %u, workgroup "
         "%ux%ux%u, threads=%llu, shared=%u bytes",
         workgroup_x, D3D12_DXIL_MAX_WORKGROUP_X, workgroup_x, workgroup_y,
         workgroup_z, threads, shared_bytes);
   }
   if (workgroup_y > D3D12_DXIL_MAX_WORKGROUP_Y) {
      return d3d12_dxil_limits_fail(
         out,
         "compute shader limits: workgroup y=%u exceeds %u, workgroup "
         "%ux%ux%u, threads=%llu, shared=%u bytes",
         workgroup_y, D3D12_DXIL_MAX_WORKGROUP_Y, workgroup_x, workgroup_y,
         workgroup_z, threads, shared_bytes);
   }
   if (workgroup_z > D3D12_DXIL_MAX_WORKGROUP_Z) {
      return d3d12_dxil_limits_fail(
         out,
         "compute shader limits: workgroup z=%u exceeds %u, workgroup "
         "%ux%ux%u, threads=%llu, shared=%u bytes",
         workgroup_z, D3D12_DXIL_MAX_WORKGROUP_Z, workgroup_x, workgroup_y,
         workgroup_z, threads, shared_bytes);
   }
   if (threads > D3D12_DXIL_MAX_THREADS) {
      return d3d12_dxil_limits_fail(
         out,
         "compute shader limits: workgroup %ux%ux%u is %llu threads, which "
         "exceeds %u threads per group, shared=%u bytes",
         workgroup_x, workgroup_y, workgroup_z, threads,
         D3D12_DXIL_MAX_THREADS, shared_bytes);
   }
   if (shared_bytes > D3D12_DXIL_MAX_SHARED_BYTES) {
      return d3d12_dxil_limits_fail(
         out,
         "compute shader limits: shared memory %u bytes exceeds %u bytes, "
         "workgroup %ux%ux%u, threads=%llu",
         shared_bytes, D3D12_DXIL_MAX_SHARED_BYTES, workgroup_x, workgroup_y,
         workgroup_z, threads);
   }
   out->reason = NULL;
   out->reason_text[0] = '\0';
   return NULL;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DXIL_PROGRAM_H */
