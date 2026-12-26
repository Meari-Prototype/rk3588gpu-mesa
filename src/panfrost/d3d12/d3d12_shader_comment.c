/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pfnRetrieveShaderComment 的实现（模块文档 rk3588gpu-win/docs/d3d12/integration/
 * capture-replay/ 与 rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）。
 *
 * 两次调用约定（说明页只有参数名，按 SAL 的
 * _Out_writes_z_(*CharacterCountIncludingNullTerminator) 与 _Inout_ 定下）：
 * - pBuffer 为空：把所需字符数（含结尾的 0）写进 *Count，返回 S_OK；
 * - *Count 小于所需：写回所需数、不写缓冲，返回 HRESULT_FROM_WIN32(
 *   ERROR_INSUFFICIENT_BUFFER)（0x8007007A，与 pfnGetSupportedVersions 的约定
 *   相同）；
 * - *Count 不小于所需：写入并把 *Count 置为所需数，返回 S_OK。
 * 计数是 WCHAR 个数。文本只含 ASCII（段名与 PanVK 统计、反汇编写的都是 ASCII），
 * 逐字节换成 WCHAR；非 ASCII 的字节原样放进 16 位字符，不丢字符。
 *
 * 文本每次调用现拼，不缓存（PIX 只在要看时调这一次）。首行写种类与管线状态的
 * 地址；每段一节 "[<段>] hash 0x<16 位散列>"，其下每项统计一行 "  <名字>: <值>"；
 * 反汇编留了时写 "  assembly:" 后每行缩进 4 格，没留时写一行怎样打开。行尾统一是
 * "\r\n"。段表与散列取管线状态对象里各段着色器的 ShaderCodeHash 前 8 字节。
 *
 * 拒绝：hDevice、*Count 或管线状态句柄为空，或句柄不是建成的管线状态对象（照
 * pfnDestroyPipelineState 的"no created marker"判法：计算对象与图形对象的建成标记
 * 都不对）时写一行原因（对象、字段与取值）返回 E_INVALIDARG。同一原因只写第一次，
 * 之后只计数。后端表没有 pipeline_describe 一项、或它失败时回它的返回码（原因由
 * 那一侧写出）。
 *
 * 内存：拼文本的缓冲按需要翻倍，是本次调用的临时分配，返回前释放。后端不分配
 * 前端的内存：sink 的三个回调只往这块缓冲里追加。
 *
 * 文档：D12-INTG
 */

#include "d3d12_shader_comment.h"

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_shader_backend.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 段表的长度上限 D3D12_SHADER_COMMENT_STAGES 在 d3d12_shader_comment.h：桥
 * （d3d12_device_panvk.c）换算 PanVK 一侧的段表时用同一个数。 */

/* 拼文本的缓冲：按需要翻倍。failed 置位后不再分配，也不写。 */
struct comment_text {
   char *data;
   size_t len;
   size_t cap;
   bool failed;
};

/* 本进程的反汇编快照（RK_D3D12_SHADER_ASM）。OpenAdapter12 读一次写它，桥
 * （d3d12_shader_panvk.c）在两个编译项里读、经 capture_ir 交给 PanVK；同一进程的
 * 适配器来自同一台机器，按最后一次打开记一份。 */
static bool asm_capture_snapshot;

static bool
comment_reserve(struct comment_text *text, size_t extra)
{
   size_t need;
   size_t cap;
   char *grown;

   if (text->failed)
      return false;
   need = text->len + extra;
   if (need <= text->cap)
      return true;
   cap = text->cap != 0 ? text->cap : 256;
   while (cap < need) {
      if (cap > (size_t)-1 / 2) {
         text->failed = true;
         return false;
      }
      cap *= 2;
   }
   grown = (char *)realloc(text->data, cap);
   if (grown == NULL) {
      text->failed = true;
      return false;
   }
   text->data = grown;
   text->cap = cap;
   return true;
}

static void
comment_append(struct comment_text *text, const char *bytes, size_t size)
{
   if (!comment_reserve(text, size))
      return;
   memcpy(text->data + text->len, bytes, size);
   text->len += size;
}

/* 追加一行（自动加 "\r\n"）。 */
static void
comment_line(struct comment_text *text, const char *fmt, ...)
{
   char stack[512];
   int n;
   va_list args;

   va_start(args, fmt);
   n = vsnprintf(stack, sizeof(stack), fmt, args);
   va_end(args);
   if (n < 0) {
      text->failed = true;
      return;
   }
   if ((size_t)n >= sizeof(stack)) {
      /* 一行超过 512 字节时重新算一次，按实际长度分配。 */
      char *heap;
      size_t need = (size_t)n + 1;

      heap = (char *)malloc(need);
      if (heap == NULL) {
         text->failed = true;
         return;
      }
      va_start(args, fmt);
      vsnprintf(heap, need, fmt, args);
      va_end(args);
      comment_append(text, heap, (size_t)n);
      free(heap);
   } else {
      comment_append(text, stack, (size_t)n);
   }
   comment_append(text, "\r\n", 2);
}

static void
comment_sink_stage(void *context, const char *name, uint64_t hash)
{
   struct comment_text *text = (struct comment_text *)context;

   comment_line(text, "[%s] hash 0x%016llx", name != NULL ? name : "(unnamed)",
                (unsigned long long)hash);
}

static void
comment_sink_stat(void *context, const char *name, const char *value)
{
   struct comment_text *text = (struct comment_text *)context;

   comment_line(text, "  %s: %s", name != NULL ? name : "(unnamed)",
                value != NULL ? value : "");
}

/* 反汇编：text 为空表示这一段没留，写一行怎样打开；非空时按 '\n' 分行，行尾的
 * '\r' 丢掉（PanVK 的反汇编以 '\n' 分行），末尾的空行不写。 */
static void
comment_sink_assembly(void *context, const char *text)
{
   struct comment_text *text_out = (struct comment_text *)context;
   const char *p;

   if (text == NULL) {
      comment_line(text_out,
                   "  assembly: not captured (set RK_D3D12_SHADER_ASM=1 before "
                   "the pipeline state is created)");
      return;
   }
   comment_line(text_out, "  assembly:");
   p = text;
   while (*p != '\0') {
      const char *newline = strchr(p, '\n');
      size_t n = newline != NULL ? (size_t)(newline - p) : strlen(p);

      if (n != 0 && p[n - 1] == '\r')
         n--;
      if (n != 0) {
         comment_append(text_out, "    ", 4);
         comment_append(text_out, p, n);
         comment_append(text_out, "\r\n", 2);
      }
      if (newline == NULL)
         break;
      p = newline + 1;
   }
}

/* 一段散列：运行时给的 ShaderCodeHash 前 8 字节，按字节次序拼成 64 位值（首字节
 * 是最高 8 位）。图形管线状态的建成行里写的是同一份哈希的 16 进制。 */
static uint64_t
comment_hash(const D3D12DDI_SHADERCACHE_HASH *hash)
{
   uint64_t value = 0;
   unsigned i;

   for (i = 0; i < 8; i++)
      value = (value << 8) | (uint64_t)hash->Hash[i];
   return value;
}

/* 拒绝行（原因键是字段名，同一原因只写第一次）。 */
static HRESULT
comment_reject(const char *key, const char *why, const void *device,
               const void *state)
{
   D3D12_LOG_ONCE(key,
                  "pfnRetrieveShaderComment: invalid argument: %s, device %p, "
                  "pipeline state %p, return E_INVALIDARG (0x80070057)",
                  why, device, state);
   return E_INVALIDARG;
}

HRESULT APIENTRY
d3d12_shader_comment_retrieve(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINESTATE hPipelineState,
   WCHAR *pBuffer, SIZE_T *CharacterCountIncludingNullTerminator)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   void *state = hPipelineState.pDrvPrivate;
   struct comment_text text = { 0 };
   struct d3d12_shader_comment_stage stages[D3D12_SHADER_COMMENT_STAGES];
   struct d3d12_shader_comment_pipeline pipeline;
   struct d3d12_shader_comment_sink sink;
   struct d3d12_pipeline_info compute_info;
   struct d3d12_pipeline_gfx_info gfx_info;
   const D3D12DDI_SHADERCACHE_HASH *hashes[D3D12_SHADER_COMMENT_STAGES] = { 0 };
   void *shaders[D3D12_SHADER_COMMENT_STAGES] = { 0 };
   unsigned stage_count = 0;
   unsigned i;
   size_t chars;
   HRESULT hr;

   if (CharacterCountIncludingNullTerminator == NULL)
      return comment_reject(
         "count is NULL", "*CharacterCountIncludingNullTerminator is NULL", dev,
         state);
   if (dev == NULL)
      return comment_reject("device is NULL", "hDevice.pDrvPrivate is NULL",
                            dev, state);
   if (state == NULL)
      return comment_reject("pipeline state handle is NULL",
                            "hPipelineState.pDrvPrivate is NULL", dev, state);

   /* 按建成标记认两路对象；都不是建成的对象时同样拒。 */
   if (d3d12_pipeline_get_info((const struct d3d12_pipeline *)state,
                               &compute_info)) {
      stages[0].name = "compute";
      stages[0].hash = comment_hash(&compute_info.hash);
      stages[0].shader =
         d3d12_pipeline_get_shader((const struct d3d12_pipeline *)state);
      stage_count = 1;
      comment_line(&text,
                   "rk3588gpu D3D12 shader comment: compute pipeline state "
                   "0x%016llx",
                   (unsigned long long)(uintptr_t)state);
   } else if (d3d12_pipeline_gfx_get_info(state, &gfx_info)) {
      /* 段的次序固定为顶点、外壳、域、几何、片段；缺席的段不列。 */
      static const char *const names[D3D12_SHADER_COMMENT_STAGES] = {
         "vertex", "hull", "domain", "geometry", "fragment",
      };
      unsigned present[D3D12_SHADER_COMMENT_STAGES];
      unsigned present_count = 0;
      void *vertex = d3d12_pipeline_gfx_get_vertex_shader(state);
      void *hull = d3d12_pipeline_gfx_get_hull_shader(state);
      void *domain = d3d12_pipeline_gfx_get_domain_shader(state);
      void *geometry = d3d12_pipeline_gfx_get_geometry_shader(state);
      void *fragment = d3d12_pipeline_gfx_get_fragment_shader(state);

      hashes[0] = &gfx_info.vertex_hash;
      shaders[0] = vertex;
      present[present_count++] = 0;
      if (gfx_info.has_tessellation) {
         hashes[1] = &gfx_info.hull_hash;
         hashes[2] = &gfx_info.domain_hash;
         shaders[1] = hull;
         shaders[2] = domain;
         present[present_count++] = 1;
         present[present_count++] = 2;
      }
      if (gfx_info.has_geometry) {
         hashes[3] = &gfx_info.geometry_hash;
         shaders[3] = geometry;
         present[present_count++] = 3;
      }
      if (gfx_info.has_pixel) {
         hashes[4] = &gfx_info.pixel_hash;
         shaders[4] = fragment;
         present[present_count++] = 4;
      }
      for (i = 0; i < present_count; i++) {
         stages[i].name = names[present[i]];
         stages[i].hash = comment_hash(hashes[present[i]]);
         stages[i].shader = shaders[present[i]];
      }
      stage_count = present_count;
      comment_line(&text,
                   "rk3588gpu D3D12 shader comment: graphics pipeline state "
                   "0x%016llx",
                   (unsigned long long)(uintptr_t)state);
   } else {
      return comment_reject("no created pipeline state",
                            "the pipeline state is not a created compute or "
                            "graphics pipeline state", dev, state);
   }

   pipeline.stage_count = stage_count;
   pipeline.stages = stages;
   sink.context = &text;
   sink.stage = comment_sink_stage;
   sink.stat = comment_sink_stat;
   sink.assembly = comment_sink_assembly;

   if (dev->backend == NULL || dev->backend->shader->pipeline_describe == NULL) {
      free(text.data);
      D3D12_LOG_ONCE("no pipeline describe entry",
                     "pfnRetrieveShaderComment: pipeline state %p, device %p: "
                     "the backend has no pipeline describe entry (backend %p), "
                     "return E_FAIL (0x80004005)",
                     state, (void *)dev, (void *)dev->backend);
      return E_FAIL;
   }
   hr = dev->backend->shader->pipeline_describe(dev, &pipeline, &sink);
   if (hr != S_OK || text.failed) {
      free(text.data);
      if (hr != S_OK)
         return hr;
      D3D12_LOG_ONCE("out of memory",
                     "pfnRetrieveShaderComment: pipeline state %p: out of "
                     "memory for the comment text, return E_OUTOFMEMORY "
                     "(0x8007000E)",
                     state);
      return E_OUTOFMEMORY;
   }

   chars = text.len + 1;
   if (pBuffer == NULL) {
      *CharacterCountIncludingNullTerminator = chars;
      free(text.data);
      return S_OK;
   }
   if (*CharacterCountIncludingNullTerminator < chars) {
      *CharacterCountIncludingNullTerminator = chars;
      free(text.data);
      return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
   }
   for (i = 0; i < text.len; i++)
      pBuffer[i] = (WCHAR)text.data[i];
   pBuffer[text.len] = 0;
   *CharacterCountIncludingNullTerminator = chars;
   free(text.data);
   return S_OK;
}

bool
d3d12_shader_comment_read_asm_switch(void)
{
   char value[8];

   if (GetEnvironmentVariableA("RK_D3D12_SHADER_ASM", value,
                               sizeof(value)) == 1 &&
       value[0] == '1' && value[1] == '\0')
      return true;
   return false;
}

void
d3d12_shader_comment_set_asm_capture(bool enabled)
{
   asm_capture_snapshot = enabled;
}

bool
d3d12_shader_comment_asm_capture_enabled(void)
{
   return asm_capture_snapshot;
}
