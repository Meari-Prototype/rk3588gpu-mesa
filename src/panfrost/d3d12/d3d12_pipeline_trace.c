/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器与管线状态的参数日志（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 与
 * rk3588gpu-win/docs/d3d12/shaders/compute-pso/）。用途、两种代码头、参数行的格式与详细开关
 * 见 d3d12_pipeline_trace.h。
 *
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_pipeline_trace.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_log.h"
#include "d3d12_log_rules.h"

/* 计数器的调用点名，汇总行里写成 ddi_trace:<成员名>。 */
#define D3D12_TRACE_FUNC "ddi_trace"

/* ---- 代码解析 ------------------------------------------------------------- *
 *
 * 下面的 d3d12_shader_code_read_info 是两种代码头的唯一一份解析：着色器对象
 * （d3d12_shader.c）、DXIL 程序的读法（d3d12_dxil_program.h 的
 * d3d12_dxil_program_read）与 DXBC 的读法（d3d12_dxbc_program.h）都先调它核对容器
 * 与部分表的长度，再在它的结果上各做自己的分类与核对。日志模块只在这一份解析之上
 * 做格式化。 */

static unsigned
trace_rd32(const unsigned char *p)
{
   unsigned v;

   memcpy(&v, p, sizeof(v));
   return v;
}

static unsigned
trace_rd16(const unsigned char *p)
{
   unsigned short v;

   memcpy(&v, p, sizeof(v));
   return v;
}

/* DXBC 容器：头、总大小与部分表。总大小与每个部分都先核对再读。 */
static void
trace_read_dxbc(const unsigned char *p, struct d3d12_shader_code_info *info)
{
   unsigned i;

   if (info->avail < D3D12_DXBC_HEADER_SIZE) {
      info->problem = "container header not readable";
      return;
   }
   info->version_major = trace_rd16(p + 20);
   info->version_minor = trace_rd16(p + 22);
   info->size = trace_rd32(p + 24);
   info->part_count = trace_rd32(p + 28);
   if (info->size < D3D12_DXBC_HEADER_SIZE) {
      info->problem = "container size is smaller than the 32-byte header";
      return;
   }
   if (info->size > D3D12_TRACE_CONTAINER_MAX) {
      info->problem = "container size above 64 MiB, parts not read";
      return;
   }
   if (info->size > info->avail) {
      info->problem = "container size exceeds the readable memory";
      return;
   }
   if (info->part_count > (info->size - D3D12_DXBC_HEADER_SIZE) / 4u) {
      info->problem = "part offset table exceeds the container size";
      return;
   }
   for (i = 0; i < info->part_count; i++) {
      unsigned off = trace_rd32(p + D3D12_DXBC_HEADER_SIZE + 4u * i);
      struct d3d12_dxbc_part part;

      /* 部分头 8 字节：FourCC 与数据大小。 */
      if (off > info->size - 8u) {
         info->problem = "part header outside the container";
         return;
      }
      part.fourcc = trace_rd32(p + off);
      part.size = trace_rd32(p + off + 4u);
      if (i < D3D12_TRACE_MAX_PARTS) {
         info->parts[i] = part;
         info->parts_listed = i + 1;
      }
      if (part.size > info->size - off - 8u) {
         info->problem = "part data exceeds the container size";
         return;
      }
   }
}

/* DXIL 程序：程序头、以双字计的长度与位码的范围。 */
static void
trace_read_dxil(const unsigned char *p, struct d3d12_shader_code_info *info)
{
   unsigned long long bitcode_end;
   const unsigned char *bc;

   if (info->avail < D3D12_DXIL_PROGRAM_HEADER_SIZE) {
      info->problem = "program header not readable";
      return;
   }
   info->program_version = trace_rd32(p);
   info->size_in_dwords = trace_rd32(p + 4);
   info->dxil_version = trace_rd32(p + 12);
   info->bitcode_offset = trace_rd32(p + 16);
   info->bitcode_size = trace_rd32(p + 20);
   if (info->size_in_dwords > D3D12_TRACE_CONTAINER_MAX / 4u) {
      info->problem = "program size above 64 MiB";
      return;
   }
   info->size = info->size_in_dwords * 4u;
   if (info->size < D3D12_DXIL_PROGRAM_HEADER_SIZE) {
      info->problem = "program size is smaller than the 24-byte header";
      return;
   }
   if (info->size > info->avail) {
      info->problem = "program size exceeds the readable memory";
      return;
   }
   bitcode_end = (unsigned long long)D3D12_DXIL_BITCODE_HEADER_OFFSET +
                 info->bitcode_offset + info->bitcode_size;
   if (bitcode_end > info->size) {
      info->problem = "bitcode outside the program";
      return;
   }
   bc = p + D3D12_DXIL_BITCODE_HEADER_OFFSET + info->bitcode_offset;
   info->bitcode_magic_ok = info->bitcode_size >= 4 && bc[0] == 'B' &&
                            bc[1] == 'C' && bc[2] == 0xC0 && bc[3] == 0xDE;
}

void
d3d12_shader_code_read_info(const void *code, size_t avail,
                            struct d3d12_shader_code_info *info)
{
   const unsigned char *p = (const unsigned char *)code;

   memset(info, 0, sizeof(*info));
   if (p == NULL) {
      info->kind = D3D12_SHADER_CODE_NULL;
      info->problem = "pShaderCode is NULL";
      return;
   }
   info->avail = avail;
   info->head_bytes = (unsigned)(avail < D3D12_TRACE_HEAD_BYTES
                                    ? avail
                                    : D3D12_TRACE_HEAD_BYTES);
   memcpy(info->head, p, info->head_bytes);
   if (avail >= 4 && trace_rd32(p) == D3D12_DXBC_FOURCC) {
      info->kind = D3D12_SHADER_CODE_DXBC;
      trace_read_dxbc(p, info);
      return;
   }
   if (avail >= 12 && trace_rd32(p + 8) == D3D12_DXIL_FOURCC) {
      info->kind = D3D12_SHADER_CODE_DXIL;
      trace_read_dxil(p, info);
      return;
   }
   info->kind = D3D12_SHADER_CODE_UNKNOWN;
   info->problem = avail < 12
                      ? "fewer than 12 readable bytes, format unknown"
                      : "neither a DXBC container nor a DXIL program header";
}

size_t
d3d12_shader_code_dump_size(const struct d3d12_shader_code_info *info,
                            const char **reason)
{
   *reason = NULL;
   switch (info->kind) {
   case D3D12_SHADER_CODE_DXBC:
   case D3D12_SHADER_CODE_DXIL:
      if (info->problem != NULL) {
         *reason = info->problem;
         return 0;
      }
      if (info->size > D3D12_TRACE_DUMP_MAX) {
         *reason = "code size above the 1 MiB dump limit";
         return 0;
      }
      return info->size;
   case D3D12_SHADER_CODE_UNKNOWN:
      *reason = info->problem;
      return info->avail < D3D12_TRACE_UNKNOWN_DUMP ? info->avail
                                                    : D3D12_TRACE_UNKNOWN_DUMP;
   default:
      *reason = info->problem;
      return 0;
   }
}

void
d3d12_trace_fourcc_text(unsigned fourcc, char *out, size_t out_size)
{
   char c[4];
   int i;

   for (i = 0; i < 4; i++) {
      c[i] = (char)((fourcc >> (8 * i)) & 0xffu);
      if (c[i] < 0x20 || c[i] > 0x7e) {
         snprintf(out, out_size, "0x%08x", fourcc);
         return;
      }
   }
   snprintf(out, out_size, "%c%c%c%c", c[0], c[1], c[2], c[3]);
}

/* 程序版本的文本：类型 0～5 写 ps、vs、gs、hs、ds、cs（mesa
 * src/microsoft/compiler/dxil_module.h 的 enum dxil_shader_kind），其余写
 * kind<编号>；后接主次版本，例如 cs_6_0。 */
void
d3d12_trace_program_text(unsigned version, char *out, size_t out_size)
{
   static const char *const kinds[] = { "ps", "vs", "gs", "hs", "ds", "cs" };
   unsigned kind = version >> 16;

   if (kind < sizeof(kinds) / sizeof(kinds[0]))
      snprintf(out, out_size, "%s_%u_%u", kinds[kind], (version >> 4) & 0xfu,
               version & 0xfu);
   else
      snprintf(out, out_size, "kind%u_%u_%u", kind, (version >> 4) & 0xfu,
               version & 0xfu);
}

/* ---- 按段拼行，装不下时换续行 --------------------------------------------- */

/* 一行由开头加若干段组成；每段（以空格起头）不拆开。当前行放不下下一段时先写出
 * 当前行，再以 "<开头> (continued):" 起一行续行。单独一段在空的续行里都放不下
 * 时（实际不会出现）截断这一段，行末写 "..."。 */

/* 一行正文最多拼到的字节数：d3d12_log 的正文达到 D3D12_LOG_BODY_MAX 字节即截断
 * 改写 "..."（d3d12_log.c 的 d3d12_log_body），这里少一个字节，整行原样写出。 */
#define TL_LINE_LIMIT (D3D12_LOG_BODY_MAX - 1)

struct trace_lines {
   d3d12_trace_emit_fn emit;
   void *user;
   /* 开头：成员名实际不超过 40 字节，留到 512 字节，续行里仍有约一半正文给段。 */
   char head[512];
   char line[D3D12_LOG_BODY_MAX + 1];
   size_t used;
   int segs; /* 当前行里已有的段数 */
   int cont; /* 当前行是续行 */
};

static void
tl_begin(struct trace_lines *tl, d3d12_trace_emit_fn emit, void *user,
         const char *member, unsigned long call)
{
   int n;

   tl->emit = emit;
   tl->user = user;
   snprintf(tl->head, sizeof(tl->head),
            "ddi trace: device core %s: call %lu", member, call);
   n = snprintf(tl->line, sizeof(tl->line), "%s", tl->head);
   tl->used = n < 0 ? 0 : (size_t)n;
   tl->segs = 0;
   tl->cont = 0;
}

static void
tl_flush(struct trace_lines *tl)
{
   int n;

   tl->emit(tl->line, tl->user);
   n = snprintf(tl->line, sizeof(tl->line), "%s (continued):", tl->head);
   tl->used = n < 0 ? 0 : (size_t)n;
   tl->segs = 0;
   tl->cont = 1;
}

static void
tl_seg(struct trace_lines *tl, const char *fmt, ...)
{
   char seg[D3D12_LOG_BODY_MAX + 1];
   va_list ap;
   size_t len;
   int n;

   va_start(ap, fmt);
   n = vsnprintf(seg, sizeof(seg), fmt, ap);
   va_end(ap);
   if (n < 0)
      return;
   len = strlen(seg);
   if (tl->used + len > TL_LINE_LIMIT && tl->segs > 0)
      tl_flush(tl);
   if (tl->used + len > TL_LINE_LIMIT) {
      /* 空的续行里也放不下：截断这一段，行末 "..."，整行恰好 TL_LINE_LIMIT。 */
      size_t keep = tl->used + 3 < TL_LINE_LIMIT ? TL_LINE_LIMIT - 3 - tl->used
                                                 : 0;

      memcpy(tl->line + tl->used, seg, keep);
      memcpy(tl->line + tl->used + keep, "...", 4);
      tl->used += keep + 3;
      tl->segs++;
      tl_flush(tl);
      return;
   }
   memcpy(tl->line + tl->used, seg, len + 1);
   tl->used += len;
   tl->segs++;
}

/* 写出最后一行；只有开头、没有段的续行不写。 */
static void
tl_end(struct trace_lines *tl)
{
   if (tl->segs > 0 || !tl->cont)
      tl->emit(tl->line, tl->user);
}

/* 句柄写成一段 " <名>=<%p>"，空句柄写 NULL（%p 与其它日志行一致，便于按句柄值
 * 对上根签名等对象的创建行）。 */
static void
tl_handle(struct trace_lines *tl, const char *name, const void *h)
{
   if (h == NULL)
      tl_seg(tl, " %s=NULL", name);
   else
      tl_seg(tl, " %s=%p", name, h);
}

/* 一组签名条目的各段：每一条写成一个段，依次写系统值、寄存器、掩码、分量类型
 * 与最小精度。条目数组的可读范围先核对：只读可读范围内的完整条目，超出部分写
 * 一段说明（组、给定项数、可读条目数与指针），不再逐条读，因为运行时给的项数
 * 不可信时逐条读会越界。 */
static void
tl_signature_entries(struct trace_lines *tl, const char *direction,
                     const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                     unsigned count)
{
   size_t need;
   size_t limit;
   size_t readable;
   unsigned full;
   unsigned i;

   if (count == 0)
      return;
   need = (size_t)count * sizeof(*entries);
   /* 请求的可读范围不超过代码长度的上限：项数不可信时，不逐页核对一大段地址
    * 空间。 */
   limit = need < D3D12_TRACE_CONTAINER_MAX ? need : D3D12_TRACE_CONTAINER_MAX;
   readable = d3d12_trace_readable_bytes(entries, limit);
   full = (unsigned)(readable / sizeof(*entries));
   if (full > count)
      full = count;
   for (i = 0; i < full; i++) {
      tl_seg(tl, " %s[%u]=SystemValue=%u Register=%u Mask=0x%x "
                 "RegisterComponentType=%u MinPrecision=%u",
             direction, i, (unsigned)entries[i].SystemValue,
             (unsigned)entries[i].Register, (unsigned)entries[i].Mask,
             (unsigned)entries[i].RegisterComponentType,
             (unsigned)entries[i].MinPrecision);
   }
   if (full < count) {
      tl_seg(tl, " IOSignatures %s: given=%u readable=%u entries at %p, the "
                 "entries beyond the readable range are not read",
             direction, count, full, (const void *)entries);
   }
}

/* 字节串的十六进制，字节间以空格分隔。out 至少 3 * n 字节。 */
static void
trace_bytes_text(const unsigned char *b, unsigned n, char *out, size_t out_size)
{
   static const char hex[] = "0123456789abcdef";
   size_t pos = 0;
   unsigned i;

   for (i = 0; i < n && pos + 3 < out_size; i++) {
      if (i > 0)
         out[pos++] = ' ';
      out[pos++] = hex[b[i] >> 4];
      out[pos++] = hex[b[i] & 0xfu];
   }
   out[pos] = '\0';
}

/* 代码的各段：格式、长度与格式各自的字段；不是 DXBC 容器时加前 64 字节。 */
static void
tl_code(struct trace_lines *tl, const struct d3d12_shader_code_info *info)
{
   char text[3 * D3D12_TRACE_HEAD_BYTES + 1];
   char fcc[16];
   unsigned i;

   switch (info->kind) {
   case D3D12_SHADER_CODE_DXBC:
      tl_seg(tl, " code=DXBC container");
      tl_seg(tl, " version=%u.%u", info->version_major, info->version_minor);
      tl_seg(tl, " size=%u", info->size);
      tl_seg(tl, " parts=%u", info->part_count);
      if (info->parts_listed > 0) {
         /* 每项最长 22 字节（分隔符、10 字节 FourCC、冒号、10 位大小）。 */
         char list[D3D12_TRACE_MAX_PARTS * 24 + 32];
         size_t pos = 0;

         for (i = 0; i < info->parts_listed; i++) {
            int n;

            d3d12_trace_fourcc_text(info->parts[i].fourcc, fcc, sizeof(fcc));
            n = snprintf(list + pos, sizeof(list) - pos, "%s%s:%u",
                         i == 0 ? " " : ",", fcc, info->parts[i].size);
            if (n < 0 || (size_t)n >= sizeof(list) - pos)
               break;
            pos += (size_t)n;
         }
         if (info->problem == NULL && info->part_count > info->parts_listed)
            snprintf(list + pos, sizeof(list) - pos, ",+%u more",
                     info->part_count - info->parts_listed);
         tl_seg(tl, "%s", list);
      }
      break;
   case D3D12_SHADER_CODE_DXIL:
      d3d12_trace_program_text(info->program_version, text, sizeof(text));
      tl_seg(tl, " code=DXIL program");
      tl_seg(tl, " program=%s (0x%08x)", text, info->program_version);
      tl_seg(tl, " size=%u (%u dwords)", info->size, info->size_in_dwords);
      tl_seg(tl, " dxil_version=0x%x", info->dxil_version);
      tl_seg(tl, " bitcode_offset=%u bitcode_size=%u", info->bitcode_offset,
             info->bitcode_size);
      if (info->problem == NULL)
         tl_seg(tl, " bitcode_magic=%s",
                info->bitcode_magic_ok ? "BC C0DE" : "not BC C0DE");
      break;
   case D3D12_SHADER_CODE_UNKNOWN:
      tl_seg(tl, " code=unknown");
      break;
   default:
      break;
   }
   if (info->kind == D3D12_SHADER_CODE_DXIL ||
       info->kind == D3D12_SHADER_CODE_UNKNOWN) {
      trace_bytes_text(info->head, info->head_bytes, text, sizeof(text));
      tl_seg(tl, " first%u=%s", info->head_bytes, text);
   }
   if (info->problem != NULL)
      tl_seg(tl, " (%s)", info->problem);
}

/* ---- 三种行 --------------------------------------------------------------- */

void
d3d12_trace_shader_lines(d3d12_trace_emit_fn emit, void *user,
                         const char *member, unsigned long call,
                         const void *device,
                         const D3D12DDIARG_CREATE_SHADER_0026 *args,
                         size_t code_avail, const D3D12DDI_HSHADER *hshader,
                         const char *result)
{
   struct trace_lines tl;
   struct d3d12_shader_code_info info;
   const D3D12DDIARG_STAGE_IO_SIGNATURES *sig;
   char hash[33];
   unsigned i;

   tl_begin(&tl, emit, user, member, call);
   tl_handle(&tl, "device", device);
   if (hshader != NULL)
      tl_handle(&tl, "hShader", hshader->pDrvPrivate);
   if (args == NULL) {
      tl_seg(&tl, " pArgs=NULL");
   } else {
      tl_handle(&tl, "hRootSignature", args->hRootSignature.pDrvPrivate);
      tl_handle(&tl, "pShaderCode", args->pShaderCode);
      tl_seg(&tl, " Flags=0x%x", (unsigned)args->Flags);
      tl_handle(&tl, "LibraryReference.hLibrary",
                args->LibraryReference.hLibrary.pDrvPrivate);
      tl_seg(&tl, " PipelineIndex=%u",
             (unsigned)args->LibraryReference.PipelineIndex);
      for (i = 0; i < 16; i++)
         snprintf(hash + 2 * i, 3, "%02x",
                  (unsigned)args->ShaderCodeHash.Hash[i]);
      tl_seg(&tl, " ShaderCodeHash=%s", hash);
      /* 像素、顶点与计算三种着色器都用联合体里的 Standard；不为空时写两份签名
       * 的项数，再逐条写出两份签名的每个条目。 */
      sig = args->IOSignatures.Standard;
      if (sig == NULL) {
         tl_seg(&tl, " IOSignatures=NULL");
      } else {
         tl_seg(&tl, " IOSignatures=%p in=%u out=%u", (const void *)sig,
                (unsigned)sig->NumInputSignatureEntries,
                (unsigned)sig->NumOutputSignatureEntries);
         tl_signature_entries(&tl, "in", sig->pInputSignature,
                              sig->NumInputSignatureEntries);
         tl_signature_entries(&tl, "out", sig->pOutputSignature,
                              sig->NumOutputSignatureEntries);
      }
      d3d12_shader_code_read_info(args->pShaderCode, code_avail, &info);
      tl_code(&tl, &info);
   }
   if (result != NULL)
      tl_seg(&tl, " -> %s", result);
   tl_end(&tl);
}

void
d3d12_trace_pso_lines(d3d12_trace_emit_fn emit, void *user, const char *member,
                      unsigned long call, const void *device,
                      const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                      const D3D12DDI_HPIPELINESTATE *hpso,
                      const D3D12DDI_HRTPIPELINESTATE *hrtpso,
                      const char *result)
{
   struct trace_lines tl;
   char rtv[8 * 12];
   size_t pos = 0;
   unsigned i;

   tl_begin(&tl, emit, user, member, call);
   tl_handle(&tl, "device", device);
   if (hpso != NULL)
      tl_handle(&tl, "hPipelineState", hpso->pDrvPrivate);
   if (hrtpso != NULL)
      tl_handle(&tl, "hRTPipelineState", hrtpso->handle);
   if (args == NULL) {
      tl_seg(&tl, " pArgs=NULL");
   } else {
      /* 字段次序与 D3D12DDIARG_CREATE_PIPELINE_STATE_0099 的声明次序相同。 */
      tl_handle(&tl, "hComputeShader", args->hComputeShader.pDrvPrivate);
      tl_handle(&tl, "hVertexShader", args->hVertexShader.pDrvPrivate);
      tl_handle(&tl, "hPixelShader", args->hPixelShader.pDrvPrivate);
      tl_handle(&tl, "hDomainShader", args->hDomainShader.pDrvPrivate);
      tl_handle(&tl, "hHullShader", args->hHullShader.pDrvPrivate);
      tl_handle(&tl, "hGeometryShader", args->hGeometryShader.pDrvPrivate);
      tl_handle(&tl, "hRootSignature", args->hRootSignature.pDrvPrivate);
      tl_handle(&tl, "hBlendState", args->hBlendState.pDrvPrivate);
      tl_seg(&tl, " SampleMask=0x%08x", (unsigned)args->SampleMask);
      tl_handle(&tl, "hRasterizerState", args->hRasterizerState.pDrvPrivate);
      tl_handle(&tl, "hDepthStencilState",
                args->hDepthStencilState.pDrvPrivate);
      tl_handle(&tl, "hElementLayout", args->hElementLayout.pDrvPrivate);
      tl_seg(&tl, " IBStripCutValue=%u", (unsigned)args->IBStripCutValue);
      tl_seg(&tl, " PrimitiveTopologyType=%u",
             (unsigned)args->PrimitiveTopologyType);
      tl_seg(&tl, " NumRenderTargets=%u", (unsigned)args->NumRenderTargets);
      for (i = 0; i < 8; i++) {
         int n = snprintf(rtv + pos, sizeof(rtv) - pos, i == 0 ? "%u" : ",%u",
                          (unsigned)args->RTVFormats[i]);

         if (n < 0 || (size_t)n >= sizeof(rtv) - pos)
            break;
         pos += (size_t)n;
      }
      tl_seg(&tl, " RTVFormats=%s", rtv);
      tl_seg(&tl, " DSVFormat=%u", (unsigned)args->DSVFormat);
      tl_seg(&tl, " SampleDesc=%u/%u", (unsigned)args->SampleDesc.Count,
             (unsigned)args->SampleDesc.Quality);
      tl_seg(&tl, " NodeMask=0x%x", (unsigned)args->NodeMask);
      tl_handle(&tl, "LibraryReference.hLibrary",
                args->LibraryReference.hLibrary.pDrvPrivate);
      tl_seg(&tl, " PipelineIndex=%u",
             (unsigned)args->LibraryReference.PipelineIndex);
      tl_seg(&tl, " ViewInstanceCount=%u",
             (unsigned)args->ViewInstancingDesc.ViewInstanceCount);
      tl_handle(&tl, "pViewInstanceLocations",
                args->ViewInstancingDesc.pViewInstanceLocations);
      tl_seg(&tl, " ViewInstancingFlags=0x%x",
             (unsigned)args->ViewInstancingDesc.Flags);
      tl_handle(&tl, "hMeshShader", args->hMeshShader.pDrvPrivate);
      tl_handle(&tl, "hAmplificationShader",
                args->hAmplificationShader.pDrvPrivate);
      tl_seg(&tl, " Flags=0x%x", (unsigned)args->Flags);
   }
   if (result != NULL)
      tl_seg(&tl, " -> %s", result);
   tl_end(&tl);
}

void
d3d12_trace_destroy_lines(d3d12_trace_emit_fn emit, void *user,
                          const char *member, unsigned long call,
                          const void *device, const char *object_name,
                          const void *object)
{
   struct trace_lines tl;

   tl_begin(&tl, emit, user, member, call);
   tl_handle(&tl, "device", device);
   tl_handle(&tl, object_name, object);
   tl_end(&tl);
}

size_t
d3d12_trace_hex_line(char *out, size_t out_size, unsigned offset,
                     const unsigned char *bytes, size_t n)
{
   static const char hex[] = "0123456789abcdef";
   /* "<8 位偏移>:" 9 字节、每字节 " xx" 3 字节、行尾换行 1 字节、结尾 '\0'。 */
   size_t need = 9 + 3 * n + 1 + 1;
   size_t pos = 9;
   size_t i;

   if (out == NULL || n > 16 || out_size < need) {
      if (out != NULL && out_size > 0)
         out[0] = '\0';
      return 0;
   }
   snprintf(out, out_size, "%08x:", offset);
   for (i = 0; i < n; i++) {
      out[pos++] = ' ';
      out[pos++] = hex[bytes[i] >> 4];
      out[pos++] = hex[bytes[i] & 0xfu];
   }
   out[pos++] = '\n';
   out[pos] = '\0';
   return pos;
}

size_t
d3d12_trace_readable_bytes(const void *p, size_t want)
{
   const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                          PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                          PAGE_EXECUTE_WRITECOPY;
   const unsigned char *base = (const unsigned char *)p;
   MEMORY_BASIC_INFORMATION mbi;
   size_t got = 0;

   if (base == NULL)
      return 0;
   while (got < want) {
      const unsigned char *region_end;

      if (VirtualQuery(base + got, &mbi, sizeof(mbi)) == 0)
         break;
      if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD) != 0 ||
          (mbi.Protect & readable) == 0)
         break;
      region_end = (const unsigned char *)mbi.BaseAddress + mbi.RegionSize;
      got = (size_t)(region_end - base);
   }
   return got < want ? got : want;
}

/* 参数行交给日志模块：详细开关打开时才写（d3d12_log_verbose 自己再判一次）。 */
static void
trace_emit_verbose(const char *line, void *user)
{
   (void)user;
   d3d12_log_verbose("%s", line);
}

/* 第几次调用要写全文：前 D3D12_TRACE_FULL_CALLS 次；登记失败时（返回 0）
 * 照写，与"只写一次"的口径一致。 */
static int
trace_full(unsigned long call)
{
   return call == 0 || call <= D3D12_TRACE_FULL_CALLS;
}

void
d3d12_trace_shader_call(const char *member, const void *device,
                        const D3D12DDIARG_CREATE_SHADER_0026 *args,
                        size_t code_avail, const D3D12DDI_HSHADER *hshader,
                        const char *result)
{
   unsigned long call = d3d12_log_count(D3D12_TRACE_FUNC, member);

   if (!d3d12_log_verbose_enabled() || !trace_full(call))
      return;
   d3d12_trace_shader_lines(trace_emit_verbose, NULL, member, call, device,
                            args, code_avail, hshader, result);
}

void
d3d12_trace_pso_call(const char *member, const void *device,
                     const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                     const D3D12DDI_HPIPELINESTATE *hpso,
                     const D3D12DDI_HRTPIPELINESTATE *hrtpso, const char *result)
{
   unsigned long call = d3d12_log_count(D3D12_TRACE_FUNC, member);

   if (!d3d12_log_verbose_enabled() || !trace_full(call))
      return;
   d3d12_trace_pso_lines(trace_emit_verbose, NULL, member, call, device, args,
                         hpso, hrtpso, result);
}

void
d3d12_trace_destroy_call(const char *member, const void *device,
                         const char *object_name, const void *object)
{
   unsigned long call = d3d12_log_count(D3D12_TRACE_FUNC, member);

   if (!d3d12_log_verbose_enabled() || !trace_full(call))
      return;
   d3d12_trace_destroy_lines(trace_emit_verbose, NULL, member, call, device,
                             object_name, object);
}
