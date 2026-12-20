/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 令牌流与 DXBC 容器的纯函数（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/）。
 *
 * 从 pShaderCode 与可读字节数识别三种形式并交出字节码种类、种类、版本与长度：
 * - DXBC 容器：有 `DXIL` 部分时按 DXIL 程序头分类（位码与长度的核对归
 *   d3d12_dxil_program.h）；没有 `DXIL` 部分而有 `SHEX` 或 `SHDR` 部分时，取该
 *   部分的数据按令牌流读。两种部分都没有时拒绝。
 * - 第三双字为 'DXIL' 的程序头：按 DXIL 程序头分类。
 * - 其余（可读字节数不少于 8）：按 SM 4/5 令牌流读。版本令牌是第 1 个双字：
 *   低 4 位次版本、4～7 位主版本、高 16 位种类；收主版本 4、5 与种类 0～5。
 *   长度是第 2 个双字，以双字计，不小于 2 且不越过可读范围。
 *
 * 头文件内 static inline，不分配内存，不写日志。容器与部分表的长度已经由
 * d3d12_shader_code_read_info 核对（problem 为空时各部分的数据都在容器之内），
 * 本文件只对令牌流的版本令牌与长度再做核对。原因串在 out->reason，对象是
 * shader code，写出字段与取值；成功时 out->reason 为 NULL。
 *
 * 文档：D12-GSH-DXBC
 */

#ifndef D3D12_DXBC_PROGRAM_H
#define D3D12_DXBC_PROGRAM_H

#include "d3d12_pipeline_trace.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 'SHEX' 与 'SHDR' 按小端读成的 32 位值。SM 5.x 的程序数据在 `SHEX` 部分，
 * SM 4.x 在 `SHDR` 部分，两种都收（dxbc-spirv 的 getCodeChunk 同一次序）。 */
#define D3D12_SHEX_FOURCC 0x58454853u
#define D3D12_SHDR_FOURCC 0x52444853u

/* 令牌流收的种类上限：0 像素、1 顶点、2 几何、3 外壳、4 域、5 计算
 * （d3d12TokenizedProgramFormat.hpp 的 D3D10_SB_TOKENIZED_PROGRAM_TYPE）。
 * 6 到 12 是状态对象用的种类，13 与 14 是网格与放大，令牌流一律不收。 */
#define D3D12_DXBC_TOKEN_KIND_MAX 5u

/* 令牌流收的主版本：SM 4 与 SM 5。 */
#define D3D12_DXBC_TOKEN_MAJOR_MAX 5u
#define D3D12_DXBC_TOKEN_MAJOR_MIN 4u

/* 字节码种类。令牌流与容器里的 `SHEX`/`SHDR` 部分是 DXBC；第三双字为 'DXIL'
 * 的程序头与容器里的 `DXIL` 部分是 DXIL。 */
enum d3d12_dxbc_bytecode {
   D3D12_DXBC_BYTECODE_DXIL,
   D3D12_DXBC_BYTECODE_DXBC,
};

/* 原因串上限。调用方读取 out->reason，不另行分配。 */
#define D3D12_DXBC_PROGRAM_REASON_MAX 384

/* 读出的字节码。reason 为 NULL 表示接受；否则指向 reason_text。 */
struct d3d12_dxbc_program {
   enum d3d12_dxbc_bytecode bytecode; /* 字节码种类：DXIL 或 DXBC */
   unsigned kind;                     /* 版本令牌高 16 位的种类 */
   unsigned model_major;              /* 版本令牌位 7:4 */
   unsigned model_minor;              /* 版本令牌位 3:0 */
   unsigned program_version;          /* 版本令牌（第 1 个双字） */
   unsigned code_size;                /* 字节码长度：DXBC 为令牌流的字节数，DXIL 为程序头里的长度 */
   const unsigned char *token;        /* bytecode 为 DXBC 时的令牌流起点；DXIL 时为 NULL */
   char reason_text[D3D12_DXBC_PROGRAM_REASON_MAX];
   const char *reason;
};

static inline const char *
d3d12_dxbc_program_fail(struct d3d12_dxbc_program *out, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason_text, sizeof(out->reason_text), fmt, ap);
   va_end(ap);
   out->reason_text[sizeof(out->reason_text) - 1] = '\0';
   out->reason = out->reason_text;
   return out->reason;
}

/* 在容器的部分表里找第一个 fourcc 相符的部分。容器已由
 * d3d12_shader_code_read_info 接受时，各部分的头与数据都在容器之内。找到返回 1。 */
static inline int
d3d12_dxbc_find_part(const unsigned char *container,
                     const struct d3d12_shader_code_info *info, unsigned fourcc,
                     const unsigned char **payload, unsigned *payload_size)
{
   unsigned i;

   for (i = 0; i < info->part_count; i++) {
      unsigned off;
      unsigned part_fourcc;
      unsigned size;

      memcpy(&off, container + D3D12_DXBC_HEADER_SIZE + 4u * i, sizeof(off));
      memcpy(&part_fourcc, container + off, sizeof(part_fourcc));
      if (part_fourcc != fourcc)
         continue;
      memcpy(&size, container + off + 4u, sizeof(size));
      *payload = container + off + 8u;
      *payload_size = size;
      return 1;
   }
   return 0;
}

/* 读令牌流：版本令牌、以双字计的长度与两个接受范围。bytes 起可读 avail 字节。 */
static inline const char *
d3d12_dxbc_program_read_tokens(struct d3d12_dxbc_program *out,
                               const unsigned char *bytes, size_t avail)
{
   unsigned version;
   unsigned dwords;

   if (avail < 8) {
      return d3d12_dxbc_program_fail(
         out,
         "shader code: DXBC token stream needs the 8-byte version token and "
         "length, readable=%llu",
         (unsigned long long)avail);
   }
   memcpy(&version, bytes, sizeof(version));
   memcpy(&dwords, bytes + 4, sizeof(dwords));
   out->bytecode = D3D12_DXBC_BYTECODE_DXBC;
   out->program_version = version;
   out->kind = version >> 16;
   out->model_major = (version >> 4) & 0xfu;
   out->model_minor = version & 0xfu;
   if (out->kind > D3D12_DXBC_TOKEN_KIND_MAX) {
      return d3d12_dxbc_program_fail(
         out,
         "shader code: DXBC token stream kind=%u is outside 0 (pixel) to 5 "
         "(compute), version token 0x%08x",
         out->kind, version);
   }
   if (out->model_major < D3D12_DXBC_TOKEN_MAJOR_MIN ||
       out->model_major > D3D12_DXBC_TOKEN_MAJOR_MAX) {
      return d3d12_dxbc_program_fail(
         out,
         "shader code: DXBC token stream major version %u is not 4 or 5, "
         "version token 0x%08x",
         out->model_major, version);
   }
   if (dwords < 2) {
      return d3d12_dxbc_program_fail(
         out,
         "shader code: DXBC token stream length %u dwords is smaller than 2, "
         "version token 0x%08x",
         dwords, version);
   }
   if ((unsigned long long)dwords * 4u > (unsigned long long)avail) {
      return d3d12_dxbc_program_fail(
         out,
         "shader code: DXBC token stream length %u dwords (%u bytes) exceeds "
         "the readable memory %llu bytes, version token 0x%08x",
         dwords, dwords * 4u, (unsigned long long)avail, version);
   }
   out->code_size = dwords * 4u;
   out->token = bytes;
   out->reason = NULL;
   out->reason_text[0] = '\0';
   return NULL;
}

/* 读代码。code 是 pShaderCode，avail 是从它起连续可读的字节数。
 * 成功返回 NULL。失败返回 out->reason。out 不可为空。
 *
 * DXIL 分类只交出程序头里的种类、版本与长度，不核位码与着色器模型：直接传入的
 * DXIL 程序与容器里的 `DXIL` 部分由 d3d12_dxil_program_read 按原来的读法核对。 */
static inline const char *
d3d12_dxbc_program_read(const void *code, size_t avail,
                        struct d3d12_dxbc_program *out)
{
   struct d3d12_shader_code_info info;
   const unsigned char *bytes;
   const unsigned char *payload;
   unsigned payload_size;
   unsigned version;
   unsigned dwords;

   memset(out, 0, sizeof(*out));
   if (code == NULL) {
      return d3d12_dxbc_program_fail(
         out, "shader code: pShaderCode=NULL, readable=%llu",
         (unsigned long long)avail);
   }
   bytes = (const unsigned char *)code;
   d3d12_shader_code_read_info(bytes, avail, &info);

   if (info.kind == D3D12_SHADER_CODE_DXBC) {
      if (info.problem != NULL) {
         return d3d12_dxbc_program_fail(
            out,
            "shader code: %s, readable=%llu, size=%u, part_count=%u",
            info.problem, (unsigned long long)info.avail, info.size,
            info.part_count);
      }
      if (d3d12_dxbc_find_part(bytes, &info, D3D12_DXIL_FOURCC, &payload,
                               &payload_size)) {
         /* 容器里的 `DXIL` 部分：数据从程序头开始，种类、版本与长度在前两个
          * 双字里；位码的核对归 d3d12_dxil_program.h。 */
         if (payload_size < 8) {
            return d3d12_dxbc_program_fail(
               out,
               "shader code: the container's DXIL part has %u bytes, smaller "
               "than the 8-byte version token and length",
               payload_size);
         }
         memcpy(&version, payload, sizeof(version));
         memcpy(&dwords, payload + 4, sizeof(dwords));
         if (dwords > D3D12_TRACE_CONTAINER_MAX / 4u) {
            return d3d12_dxbc_program_fail(
               out,
               "shader code: the container's DXIL part declares %u dwords, "
               "above 64 MiB",
               dwords);
         }
         out->bytecode = D3D12_DXBC_BYTECODE_DXIL;
         out->program_version = version;
         out->kind = version >> 16;
         out->model_major = (version >> 4) & 0xfu;
         out->model_minor = version & 0xfu;
         out->code_size = dwords * 4u;
         out->reason = NULL;
         return NULL;
      }
      if (d3d12_dxbc_find_part(bytes, &info, D3D12_SHEX_FOURCC, &payload,
                               &payload_size) ||
          d3d12_dxbc_find_part(bytes, &info, D3D12_SHDR_FOURCC, &payload,
                               &payload_size)) {
         /* 容器里的程序数据：部分的数据就是令牌流。 */
         return d3d12_dxbc_program_read_tokens(out, payload, payload_size);
      }
      return d3d12_dxbc_program_fail(
         out,
         "shader code: container has no DXIL, SHEX or SHDR part, part_count=%u",
         info.part_count);
   }

   if (info.kind == D3D12_SHADER_CODE_DXIL) {
      /* 第三双字是 'DXIL' 的程序头。长度与位码的核对归 d3d12_dxil_program.h。 */
      memcpy(&version, bytes, sizeof(version));
      memcpy(&dwords, bytes + 4, sizeof(dwords));
      if (dwords > D3D12_TRACE_CONTAINER_MAX / 4u) {
         return d3d12_dxbc_program_fail(
            out, "shader code: the DXIL program header declares %u dwords, "
                 "above 64 MiB",
            dwords);
      }
      out->bytecode = D3D12_DXBC_BYTECODE_DXIL;
      out->program_version = version;
      out->kind = version >> 16;
      out->model_major = (version >> 4) & 0xfu;
      out->model_minor = version & 0xfu;
      out->code_size = dwords * 4u;
      out->reason = NULL;
      return NULL;
   }

   /* 两种头都不是：当作令牌流读。 */
   return d3d12_dxbc_program_read_tokens(out, bytes, avail);
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DXBC_PROGRAM_H */
