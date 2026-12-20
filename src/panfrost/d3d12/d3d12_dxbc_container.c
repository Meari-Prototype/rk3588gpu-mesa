/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 容器的合成（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/）。
 *
 * 格式与规则见 d3d12_dxbc_container.h 的文件头与 design.md 的"容器的合成"
 * 一节。
 *
 * 文档：D12-GSH-DXBC
 */

#include "d3d12_dxbc_container.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---- 容器 ---------------------------------------------------------------- */

/* 'SHEX' 与 'SHDR' 按小端读成的 32 位值，与 d3d12_dxbc_program.h 相同。 */
#define D3D12_SHEX_FOURCC 0x58454853u
#define D3D12_SHDR_FOURCC 0x52444853u

static int
d3d12_dxbc_container_fail(struct d3d12_dxbc_container_result *result,
                          const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(result->reason_text, sizeof(result->reason_text), fmt, ap);
   va_end(ap);
   result->reason_text[sizeof(result->reason_text) - 1] = '\0';
   result->reason = result->reason_text;
   return -1;
}

int
d3d12_dxbc_container_write(const struct d3d12_dxbc_container_build *in,
                           unsigned char *buf, size_t cap,
                           struct d3d12_dxbc_container_result *result)
{
   unsigned version;
   unsigned kind;
   unsigned major;
   unsigned code_fourcc;
   unsigned part_count;
   unsigned total;
   unsigned offset;
   unsigned i;

   if (in == NULL || result == NULL)
      return -1;
   memset(result, 0, sizeof(*result));

   if (in->token == NULL) {
      return d3d12_dxbc_container_fail(
         result, "shader container: token stream is NULL, readable=%llu",
         (unsigned long long)in->token_size);
   }
   if (in->token_size < 8u) {
      return d3d12_dxbc_container_fail(
         result,
         "shader container: token stream is %u bytes, smaller than the 8-byte "
         "version token and length",
         in->token_size);
   }
   if (in->token_size % 4u != 0u) {
      return d3d12_dxbc_container_fail(
         result, "shader container: token stream is %u bytes, not a multiple "
                 "of 4",
         in->token_size);
   }
   if (in->token_size > D3D12_DXBC_CONTAINER_TOKEN_MAX) {
      return d3d12_dxbc_container_fail(
         result, "shader container: token stream is %u bytes, above the %u-byte "
                 "limit",
         in->token_size, (unsigned)D3D12_DXBC_CONTAINER_TOKEN_MAX);
   }
   if (in->input_signature == NULL || in->output_signature == NULL) {
      return d3d12_dxbc_container_fail(
         result,
         "shader container: input or output signature chunk is NULL (empty "
         "signatures are 16-byte chunks, not NULL)");
   }
   if (in->patch_signature == NULL && in->patch_signature_size != 0u) {
      return d3d12_dxbc_container_fail(
         result, "shader container: patch constant signature chunk is NULL "
                 "with %u bytes",
         in->patch_signature_size);
   }
   if (in->patch_signature != NULL && in->patch_signature_size == 0u) {
      return d3d12_dxbc_container_fail(
         result, "shader container: patch constant signature chunk has 0 bytes");
   }

   /* 三份签名部件都来自 d3d12_dxbc_signature_write：部件头 8 字节加至少
    * 条目数与保留双字，数据按 4 字节对齐。 */
   if (in->input_signature_size < 16u || in->input_signature_size % 4u != 0u) {
      return d3d12_dxbc_container_fail(
         result,
         "shader container: input signature chunk is %u bytes, not a signature "
         "chunk of at least 16 bytes",
         in->input_signature_size);
   }
   if (in->output_signature_size < 16u || in->output_signature_size % 4u != 0u) {
      return d3d12_dxbc_container_fail(
         result,
         "shader container: output signature chunk is %u bytes, not a signature "
         "chunk of at least 16 bytes",
         in->output_signature_size);
   }
   if (in->patch_signature != NULL &&
       (in->patch_signature_size < 16u || in->patch_signature_size % 4u != 0u)) {
      return d3d12_dxbc_container_fail(
         result,
         "shader container: patch constant signature chunk is %u bytes, not a "
         "signature chunk of at least 16 bytes",
         in->patch_signature_size);
   }

   /* 令牌流的种类与主版本与识别的接受范围相同；程序数据部分按主版本取
    * 标签：SM 5 在 SHEX，SM 4 在 SHDR（fxc 的写法，翻译库两种都认）。 */
   memcpy(&version, in->token, sizeof(version));
   kind = version >> 16;
   major = (version >> 4) & 0xfu;
   if (kind > 5u) {
      return d3d12_dxbc_container_fail(
         result,
         "shader container: token stream kind=%u is outside 0 (pixel) to 5 "
         "(compute), version token 0x%08x",
         kind, version);
   }
   if (major != 4u && major != 5u) {
      return d3d12_dxbc_container_fail(
         result,
         "shader container: token stream major version %u is not 4 or 5, "
         "version token 0x%08x",
         major, version);
   }
   code_fourcc = (major >= 5u) ? D3D12_SHEX_FOURCC : D3D12_SHDR_FOURCC;

   /* 大小：头 32 字节、部分偏移表、三份签名部件与程序数据部分。签名部件
    * 字节自带部件头（标签与数据大小），各占一份完整的部件；程序数据部分
    * 按 8 字节部件头加令牌流写。签名部件的数据按 4 字节对齐
    * （d3d12_dxbc_signature_write 已对齐），令牌流长度是 4 的倍数，容器里
    * 不再另加填充。 */
   part_count = (in->patch_signature != NULL) ? 4u : 3u;
   total = 32u + 4u * part_count + in->input_signature_size +
           in->output_signature_size + 8u + in->token_size;
   if (in->patch_signature != NULL)
      total += in->patch_signature_size;
   if (total > D3D12_DXBC_CONTAINER_MAX_SIZE) {
      return d3d12_dxbc_container_fail(
         result, "shader container: container needs %u bytes, above the %u-byte "
                 "limit",
         total, (unsigned)D3D12_DXBC_CONTAINER_MAX_SIZE);
   }
   if (cap < total) {
      return d3d12_dxbc_container_fail(
         result, "shader container: container needs %u bytes, capacity is %llu",
         total, (unsigned long long)cap);
   }

   /* 头：FourCC、摘要、主次版本、总大小、部分数。摘要写 DDI 给的
    * ShaderCodeHash；翻译库解析时不核它。 */
   memcpy(buf, "DXBC", 4);
   if (in->hash != NULL)
      memcpy(buf + 4, in->hash, D3D12_DXBC_CONTAINER_HASH_SIZE);
   else
      memset(buf + 4, 0, D3D12_DXBC_CONTAINER_HASH_SIZE);
   memset(buf + 20, 1, 1); /* 主版本 1（fxc 的写法） */
   memset(buf + 22, 0, 1); /* 次版本 0 */
   memcpy(buf + 24, &total, sizeof(total));
   memcpy(buf + 28, &part_count, sizeof(part_count));

   /* 部分偏移表与部分本体：次序是 ISG1、OSG1、PSG1（有则加）、程序数据。
    * 签名部件字节自带部件头（标签与数据大小），整体拷入，各占部件本身的
    * 字节数；程序数据按 8 字节部件头加令牌流写。 */
   offset = 32u + 4u * part_count;
   for (i = 0; i < part_count; i++) {
      unsigned char *part = buf + offset;
      const unsigned char *chunk;
      unsigned size; /* 部件占用的字节数（部件头加数据） */

      if (i == 0u) {
         chunk = in->input_signature;
         size = in->input_signature_size;
      } else if (i == 1u) {
         chunk = in->output_signature;
         size = in->output_signature_size;
      } else if (i == 2u && in->patch_signature != NULL) {
         chunk = in->patch_signature;
         size = in->patch_signature_size;
      } else {
         /* 程序数据部分（没有 PSG1 时在 i == 2 到达）。 */
         chunk = NULL;
         memcpy(part, &code_fourcc, sizeof(code_fourcc));
         memcpy(part + 4, &in->token_size, sizeof(in->token_size));
         memcpy(part + 8, in->token, in->token_size);
         size = 8u + in->token_size;
      }

      memcpy(buf + 32 + 4u * i, &offset, sizeof(offset));
      if (chunk != NULL)
         memcpy(part, chunk, size);
      offset += size;
   }

   result->size = total;
   result->reason = NULL;
   return 0;
}
