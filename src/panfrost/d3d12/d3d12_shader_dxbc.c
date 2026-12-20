/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 令牌流译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-spirv/）。
 *
 * 翻译库的 DXBC 入口要的是 DXBC 容器，驱动手上只有令牌流与三组 DDI 签名条目，
 * 因此本文件做两件事：
 *
 * 1. 合成临时容器（d3d12_shader_dxbc_build）：按 d3d12_dxbc_signature.c 的规则
 *    把 DDI 条目写成签名部件，与令牌流一起装进容器（头 32 字节、部分表、签名
 *    部件、程序数据部分；程序数据的标签按令牌流主版本取 `SHEX` 或 `SHDR`）。
 *    头里的摘要写 DDI 建着色器时给的 ShaderCodeHash，翻译库解析容器时不核它。
 *    签名条目不带语义名，语义名由合成规则给出（阶段之间按寄存器与分量对位）。
 *    外壳（3）与域（4）合成四份部件：`ISG1`、`OSG1`、`PSG1`（对象的补丁常量
 *    签名，外壳是输出、域是输入）与程序数据；其余阶段仍是 `ISG1`、`OSG1` 与
 *    程序数据三份。
 * 2. 翻译入口：计算阶段的 d3d12_shader_dxbc_translate、图形阶段（顶点、像素、
 *    几何、外壳与域）的 d3d12_shader_dxbc_translate_gfx 与带补丁位置偏移的
 *    d3d12_shader_dxbc_translate_gfx_patch，都转交 d3d12_shader_dxil.c 的共用
 *    部分。图形入口另带像素阶段的两个输出选项，与 DXIL 的图形入口同形。
 *
 * 容器不存进着色器对象：每次翻译临时合成，翻译结束即释放。解析之后的步骤
 * （转换器、选项、根签名设置、四个重映射回调、结果提取与失败行）与 DXIL 走
 * 同一份代码，见 d3d12_shader_dxil.c。
 *
 * 文档：D12-GSH-DBSPV
 */

#include "d3d12_shader_dxbc.h"

#include "d3d12_dxbc_container.h"
#include "d3d12_dxbc_signature.h"
#include "d3d12_shader.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* 容器头 32 字节，部分表每项 4 字节，程序数据部分另有 8 字节部件头。 */
#define DXBC_HEADER_BYTES 32u
#define DXBC_PART_OFFSET_BYTES 4u
#define DXBC_PART_HEADER_BYTES 8u

/* 本文件合成的容器最多四份部件：`ISG1`、`OSG1`、`PSG1`（只有外壳与域）与
 * 程序数据；其余阶段三份。大小按上限四份备，实际份数由容器写出。 */
#define DXBC_PART_COUNT 4u

static void
set_reason(char *reason, size_t reason_size, const char *fmt, ...)
{
   va_list ap;

   if (reason == NULL || reason_size == 0)
      return;
   va_start(ap, fmt);
   vsnprintf(reason, reason_size, fmt, ap);
   va_end(ap);
   reason[reason_size - 1] = '\0';
}

int
d3d12_shader_dxbc_build(const struct d3d12_dxil_program *program,
                        const struct d3d12_shader_info *info,
                        void **bytes_out, unsigned *size_out,
                        char *reason, size_t reason_size)
{
   struct d3d12_dxbc_signature_result signature;
   struct d3d12_dxbc_container_build build;
   struct d3d12_dxbc_container_result container;
   unsigned char input_signature[D3D12_DXBC_SIGNATURE_MAX_SIZE];
   unsigned char output_signature[D3D12_DXBC_SIGNATURE_MAX_SIZE];
   unsigned char patch_signature[D3D12_DXBC_SIGNATURE_MAX_SIZE];
   unsigned input_size;
   unsigned output_size;
   unsigned patch_size;
   bool is_tess;
   size_t total;
   unsigned char *bytes;

   if (bytes_out == NULL || size_out == NULL)
      return -1;
   *bytes_out = NULL;
   *size_out = 0;
   if (reason != NULL && reason_size != 0)
      reason[0] = '\0';

   /* 令牌流与签名条目都在着色器对象里：对象按同一份规则收下过，这里再核一遍
    * 是因为翻译入口可以单独收到一份程序（调用方不必先建对象）。 */
   if (program == NULL) {
      set_reason(reason, reason_size, "shader container: program=NULL");
      return -1;
   }
   if (program->bytecode != D3D12_DXBC_BYTECODE_DXBC) {
      set_reason(reason, reason_size,
                 "shader container: the program is not a DXBC token stream "
                 "(bytecode=%u), program_version=0x%08x",
                 (unsigned)program->bytecode, program->program_version);
      return -1;
   }
   if (program->token == NULL || program->token_size == 0) {
      set_reason(reason, reason_size,
                 "shader container: token=NULL or token_size=0, "
                 "program_version=0x%08x",
                 program->program_version);
      return -1;
   }
   if (info == NULL) {
      set_reason(reason, reason_size,
                 "shader container: the shader signatures are not available, "
                 "the token stream needs the input and output signature "
                 "entries, %u bytes of tokens",
                 program->token_size);
      return -1;
   }
   if ((info->input_count != 0 && info->input_signature == NULL) ||
       (info->output_count != 0 && info->output_signature == NULL) ||
       (info->patch_count != 0 && info->patch_signature == NULL)) {
      set_reason(reason, reason_size,
                 "shader container: signature entries are NULL with "
                 "in=%u out=%u patch=%u entries",
                 info->input_count, info->output_count, info->patch_count);
      return -1;
   }

   is_tess = program->kind == D3D12_DXIL_SHADER_HULL ||
             program->kind == D3D12_DXIL_SHADER_DOMAIN;

   /* 签名部件：条目数为 0 时也写出 16 字节的空部件（容器里的部件不能缺，
    * 翻译库见到空部件按空签名处理）。外壳与域多写一份 `PSG1`，由对象的补丁
    * 常量签名合成（外壳是补丁常量输出，域是补丁常量输入）；其余阶段三份
    * 部件，`PSG1` 不写。 */
   if (d3d12_dxbc_signature_write(info->input_signature, info->input_count,
                                  D3D12_ISG1_FOURCC, program->kind,
                                  input_signature, sizeof(input_signature),
                                  &signature) != 0) {
      set_reason(reason, reason_size, "%s",
                 signature.reason != NULL
                    ? signature.reason
                    : "shader signature: the input signature was not written");
      return -1;
   }
   input_size = (unsigned)signature.size;
   if (d3d12_dxbc_signature_write(info->output_signature, info->output_count,
                                  D3D12_OSG1_FOURCC, program->kind,
                                  output_signature, sizeof(output_signature),
                                  &signature) != 0) {
      set_reason(reason, reason_size, "%s",
                 signature.reason != NULL
                    ? signature.reason
                    : "shader signature: the output signature was not written");
      return -1;
   }
   output_size = (unsigned)signature.size;
   patch_size = 0;
   if (is_tess) {
      if (d3d12_dxbc_signature_write(info->patch_signature, info->patch_count,
                                     D3D12_PSG1_FOURCC, program->kind,
                                     patch_signature, sizeof(patch_signature),
                                     &signature) != 0) {
         set_reason(reason, reason_size, "%s",
                    signature.reason != NULL
                       ? signature.reason
                       : "shader signature: the patch constant signature was "
                         "not written");
         return -1;
      }
      patch_size = (unsigned)signature.size;
   }

   total = DXBC_HEADER_BYTES + DXBC_PART_COUNT * DXBC_PART_OFFSET_BYTES +
           input_size + output_size + patch_size + DXBC_PART_HEADER_BYTES +
           program->token_size;
   if (total > D3D12_DXBC_CONTAINER_MAX_SIZE) {
      set_reason(reason, reason_size,
                 "shader container: container needs %llu bytes, above the "
                 "%u-byte limit, token stream is %u bytes",
                 (unsigned long long)total,
                 (unsigned)D3D12_DXBC_CONTAINER_MAX_SIZE, program->token_size);
      return -1;
   }

   bytes = malloc(total);
   if (bytes == NULL) {
      set_reason(reason, reason_size,
                 "shader container: out of memory for the %llu-byte container",
                 (unsigned long long)total);
      return -1;
   }
   build.token = program->token;
   build.token_size = program->token_size;
   build.input_signature = input_signature;
   build.input_signature_size = input_size;
   build.output_signature = output_signature;
   build.output_signature_size = output_size;
   if (is_tess) {
      build.patch_signature = patch_signature;
      build.patch_signature_size = patch_size;
   } else {
      build.patch_signature = NULL;
      build.patch_signature_size = 0;
   }
   build.hash = info->hash.Hash;

   if (d3d12_dxbc_container_write(&build, bytes, total, &container) != 0) {
      free(bytes);
      set_reason(reason, reason_size, "%s",
                 container.reason != NULL
                    ? container.reason
                    : "shader container: the container was not written");
      return -1;
   }
   *bytes_out = bytes;
   *size_out = (unsigned)container.size;
   return 0;
}

void
d3d12_shader_dxbc_free(void *bytes)
{
   free(bytes);
}

const char *
d3d12_shader_dxbc_translate(const struct d3d12_dxil_program *program,
                            const struct d3d12_shader_info *info,
                            const struct d3d12_root_signature *root_signature,
                            struct d3d12_shader_dxil_output *out)
{
   /* 字节码种类、程序种类与签名条目在共用部分核（info 非空即本入口），
    * 失败行与 DXIL 入口同格式。 */
   return d3d12_shader_dxil_translate_dxbc(program, info, root_signature, out);
}

const char *
d3d12_shader_dxbc_translate_gfx(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   struct d3d12_shader_dxil_output *out)
{
   /* 像素阶段的两个输出选项原样转交共用部分：与 DXIL 的图形入口是同一份实现。
    * 外壳与域的补丁位置偏移走下面的带 patch 入口。 */
   return d3d12_shader_dxil_translate_dxbc_gfx(program, info, root_signature,
                                               dual_source_blending,
                                               sample_count, out);
}

const char *
d3d12_shader_dxbc_translate_gfx_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   struct d3d12_shader_dxil_output *out)
{
   /* 带补丁位置偏移的图形入口（D12-GTS-TESS）：转交 d3d12_shader_dxil.c 的
    * 同名 DXBC 入口，与 DXIL 的带 patch 入口同形（DXBC 一路不带着色器能力，
    * 三个按能力打开的选项都不设）。 */
   return d3d12_shader_dxil_translate_dxbc_gfx_patch(
      program, info, root_signature, dual_source_blending, sample_count,
      patch_location_offset_in, patch_location_offset_out, out);
}
