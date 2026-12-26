/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 计算管线状态的实现（模块文档 rk3588gpu-win/docs/d3d12/shaders/compute-pso/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）。对象布局、三个设备核心表项的取舍、
 * 返回码与建成行见 d3d12_pipeline.h。
 *
 * 三个入口由计算与图形两条路径共用：pipeline_route 按参数结构里的着色器句柄
 * 分路，只有计算着色器走本文件的计算路径（行为不变），只有顶点着色器走
 * d3d12_pipeline_gfx.c 的图形路径。图形路径的对象在同一个句柄的私有内存里，销毁
 * 入口按对象头的建成标记选路径。
 *
 * 计算路径的一个管线状态的创建是同步的，依次为：校验参数结构 → 用
 * d3d12_dxil_program_read 从着色器对象的代码副本读出程序 → 译成 SPIR-V（DXIL 经
 * d3d12_shader_dxil_translate_caps，DXBC 经 d3d12_shader_dxbc_translate；资源覆盖
 * 在翻译时核对，个数随翻译结果交回）→ 按翻译结果的工作组判上限 → 设备后端表的
 * shader_compile 在内部逻辑设备上编成 Mali 二进制 → 按编译结果的工作组与共享内存
 * 判上限 → 记下摘要并写建成行。交给编译入口的
 * 入口名是 SPIR-V 码流里的那个（D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT，翻译库恒写
 * main）；翻译输出 entry_point 里的 DXIL 一侧的名字仅写入日志，管线状态不保存
 * 它。三段按相反次序
 * 收尾：编译失败先放掉 SPIR-V；上限拒绝发生在编译之后时，先把编译结果交回后端
 * 表的 shader_destroy；翻译失败没有可放的中间结果，校验失败什么都不建。设备上
 * 因此不会留下半个对象。
 *
 * 对象只存编译结果的不透明指针与一份摘要，不存着色器对象里的代码指针，也不存
 * 运行时代码：开发板实测运行时在管线状态建成之后立即销毁着色器对象，销毁着色器
 * 之后再拆管线状态。PanVK 的着色器对象持有内部逻辑设备上的 GPU 内存，
 * pfnDestroyPipelineState 把它交回后端表的 shader_destroy。
 *
 * 拒绝的写法与着色器对象相同：每一类拒绝有固定的原因键，第一次写全文（对象、
 * 字段与取值），之后只计数。
 *
 * 着色器缓存：校验通过
 * 之后、翻译之前按 d3d12_cache_rules.h 的键查运行时的缓存。命中时用反序列化交回
 * 的 PanVK 着色器、跳过翻译与编译，摘要由后端表的 shader_cache_info 一项取回；
 * 未命中仍然翻译与编译，之后的全部校验（工作组、共享内存上限）都过了才经存值
 * 回调存入。缓存未启用、布局的哈希算不出或任一缓存失败都按未命中处理，编译路径
 * 与接入之前逐条相同。键的副本在创建时存进对象（堆上，销毁时释放），供管线库
 * 取用。
 *
 * 管线库：运行时的 LibraryReference 非空时，按库句柄与
 * PipelineIndex 取条目。条目存在、只有计算一段、且那一阶段的键
 * 与本管线要用的键逐字节相同时，反序列化条目的字节、经后端表的 shader_cache_info
 * 补回摘要，跳过翻译与编译；取不到、键不同或反序列化失败时写一行原因（库句柄、
 * 下标、哪一段、键前 8 字节），照普通建管线编译。管线库只存管线状态，不存单独的
 * 着色器对象；建着色器一侧的 LibraryReference 由 d3d12_shader.c 只写原因后忽略。
 *
 * 文档：D12-DXIL-CPSO
 */

#include "d3d12_pipeline.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_pipeline_trace.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_backend.h"
#include "d3d12_shader_cache.h"
#include "d3d12_shader_dxbc.h"
#include "d3d12_shader_dxil.h"

/* 建成的对象在头部里的标记；销毁时据此判断对象是否建成过。 */
#define D3D12_PIPELINE_MAGIC 0x204F5350u /* 'PSO ' 按小端读成的 32 位值 */

/* D3D12DDI_PIPELINE_STATE_FLAGS 的已知位：0x4 动态深度偏移、0x8 动态索引缓冲
 * 裁剪值，两位都只对图形管线有意义。 */
#define D3D12_PIPELINE_KNOWN_FLAGS 0xcu
#define D3D12_PIPELINE_GRAPHICS_FLAGS 0xcu

struct d3d12_pipeline {
   unsigned magic;
   unsigned program_version; /* 程序头第 1 个双字：(类型 << 16) | 模型 */
   D3D12DDI_SHADERCACHE_HASH hash;
   unsigned workgroup[3];
   unsigned shared_size;
   unsigned binary_size;
   unsigned push_constant_dwords;
   struct d3d12_pipeline_root_signature root_signature;
   void *panvk_shader;         /* 内部逻辑设备上的编译结果，拆对象时交回后端 */
   struct d3d12_device *device; /* 存活管线状态计数的归属 */
   /* 创建时存下的缓存键（键 1884 字节，在堆上，销毁时释放）。
    * 管线库按 d3d12_pipeline_get_cache_key 取用。 */
   struct d3d12_cache_key *cache_key;
};

/* 校验通过之后的取值：翻译与编译按它取代码、根签名布局与推常量字节数。 */
struct d3d12_pipeline_checked {
   struct d3d12_shader_info shader;
   struct d3d12_root_signature_layout root_signature;
};

/* 参数结构走哪条路径：有计算着色器走计算路径，其余带图形阶段（顶点、网格或放大）
 * 的走图形路径。两个入口先按它分路，再各按自己的判断校验。计算与顶点都有、或
 * 计算与网格一类都有时，交计算路径的检查拒绝（它写原因、返回 E_NOTIMPL）。只有放大
 * 段而没有网格段返回 E_INVALIDARG（放大段只能与网格段一起编译）。网格段与顶点、外壳、
 * 域或几何段的组合交给图形路径的检查拒绝，那里写出各句柄。什么都没有时回
 * E_INVALIDARG。这些组合都写出原因，便于在日志里认出来。
 *
 * 网格管线没有顶点段，因此"有网格段"与"有顶点段"一样走图形路径。 */
static HRESULT
pipeline_route(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
               bool *out_graphics, char *reason, size_t reason_size,
               const char **key)
{
   bool has_compute;
   bool has_vertex;
   bool has_mesh;
   bool has_amplification;

   *out_graphics = false;
   *key = "arguments";
   if (args == NULL) {
      snprintf(reason, reason_size, "pArgs is NULL");
      return E_INVALIDARG;
   }
   has_compute = args->hComputeShader.pDrvPrivate != NULL;
   has_vertex = args->hVertexShader.pDrvPrivate != NULL;
   has_mesh = args->hMeshShader.pDrvPrivate != NULL;
   has_amplification = args->hAmplificationShader.pDrvPrivate != NULL;
   *key = "shader route";
   if (has_compute && has_vertex) {
      snprintf(reason, reason_size,
               "hComputeShader=%p and hVertexShader=%p are both set, a pipeline "
               "state takes a compute shader or a graphics set, not both",
               args->hComputeShader.pDrvPrivate,
               args->hVertexShader.pDrvPrivate);
      return E_INVALIDARG;
   }
   if (has_compute && (has_mesh || has_amplification)) {
      /* 计算路径的检查拒绝网格与放大句柄并写出它们，返回 E_NOTIMPL。 */
      *out_graphics = false;
      *key = NULL;
      return S_OK;
   }
   if (has_amplification && !has_mesh) {
      snprintf(reason, reason_size,
               "hAmplificationShader=%p is set without hMeshShader, an "
               "amplification stage is only compiled together with a mesh "
               "stage",
               args->hAmplificationShader.pDrvPrivate);
      *key = "mesh pipeline";
      return E_INVALIDARG;
   }
   if (has_mesh) {
      *out_graphics = true;
      *key = NULL;
      return S_OK;
   }
   if (!has_compute && !has_vertex) {
      snprintf(reason, reason_size,
               "neither hComputeShader nor hVertexShader is set, a pipeline "
               "state needs one of them (hPixelShader=%p hDomainShader=%p "
               "hHullShader=%p hGeometryShader=%p hMeshShader=%p "
               "hAmplificationShader=%p)",
               args->hPixelShader.pDrvPrivate, args->hDomainShader.pDrvPrivate,
               args->hHullShader.pDrvPrivate, args->hGeometryShader.pDrvPrivate,
               args->hMeshShader.pDrvPrivate,
               args->hAmplificationShader.pDrvPrivate);
      return E_INVALIDARG;
   }
   *out_graphics = has_vertex;
   *key = NULL;
   return S_OK;
}

SIZE_T
d3d12_pipeline_private_size(void)
{
   return sizeof(struct d3d12_pipeline);
}

HRESULT
d3d12_pipeline_check_common(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                            char *reason, size_t reason_size, const char **key)
{
   /* 库引用不再在这里拒绝。运行时给的 LibraryReference 由两条建立
    * 路径各按自己的阶段按下标取条目（见 d3d12_pipeline.c 与 d3d12_pipeline_gfx.c
    * 的建管线一处）；取不到或键不同时写原因后照普通建管线编译。 */
   *key = "node mask";
   if (args->NodeMask != 0 && args->NodeMask != 1) {
      snprintf(reason, reason_size,
               "NodeMask=0x%x is not 0 or 1, only node 0 and node 1 are "
               "accepted",
               (unsigned)args->NodeMask);
      return E_INVALIDARG;
   }

   *key = "pipeline flags";
   if (((unsigned)args->Flags & ~D3D12_PIPELINE_KNOWN_FLAGS) != 0) {
      snprintf(reason, reason_size,
               "Flags=0x%x has bits outside the known 0x%x (dynamic depth bias "
               "0x4, dynamic index buffer strip cut 0x8)",
               (unsigned)args->Flags, D3D12_PIPELINE_KNOWN_FLAGS);
      return E_INVALIDARG;
   }
   *key = NULL;
   return S_OK;
}

unsigned
d3d12_pipeline_shader_handles(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                              bool with_vertex_pixel, char *out,
                              size_t out_size)
{
   static const char *const names[] = {
      "hVertexShader", "hPixelShader",      "hDomainShader", "hHullShader",
      "hGeometryShader", "hMeshShader",     "hAmplificationShader",
   };
   const void *handles[] = {
      args->hVertexShader.pDrvPrivate,      args->hPixelShader.pDrvPrivate,
      args->hDomainShader.pDrvPrivate,      args->hHullShader.pDrvPrivate,
      args->hGeometryShader.pDrvPrivate,    args->hMeshShader.pDrvPrivate,
      args->hAmplificationShader.pDrvPrivate,
   };
   size_t used = 0;
   unsigned count = 0;
   unsigned i;

   out[0] = '\0';
   for (i = with_vertex_pixel ? 0 : 2; i < sizeof(handles) / sizeof(handles[0]);
        i++) {
      int n;

      if (handles[i] == NULL)
         continue;
      n = snprintf(out + used, out_size - used, "%s%s=%p", count == 0 ? "" : " ",
                   names[i], handles[i]);
      if (n < 0 || (size_t)n >= out_size - used)
         break;
      used += (size_t)n;
      count++;
   }
   if (count == 0)
      snprintf(out, out_size, "(none)");
   return count;
}

void
d3d12_pipeline_hash_text(const D3D12DDI_SHADERCACHE_HASH *hash, char *out,
                         size_t out_size)
{
   unsigned i;

   if (out_size == 0)
      return;
   out[0] = '\0';
   for (i = 0; i < D3D12_DXIL_SHADER_HASH_BYTES && 2 * i + 2 <= out_size; i++)
      snprintf(out + 2 * i, 3, "%02x", (unsigned)hash->Hash[i]);
}

/* ---- 着色器缓存的接入 -------------------------------------- */

void
d3d12_pipeline_cache_key_text(const struct d3d12_cache_key *key, char *out,
                              size_t out_size)
{
   unsigned i;

   if (out == NULL || out_size == 0)
      return;
   out[0] = '\0';
   if (key == NULL)
      return;
   /* 键的前 8 字节就是 ShaderCodeHash 的前 8 字节，写成 16 位
    * 十六进制，日志行里认得出是哪一个着色器。 */
   for (i = 0; i < 8 && 2 * i + 2 <= out_size; i++)
      snprintf(out + 2 * i, 3, "%02x", (unsigned)key->bytes[i]);
}

bool
d3d12_pipeline_cache_root_signature_hash(
   const struct d3d12_root_signature *root_signature, uint64_t *out_hash)
{
   struct d3d12_root_signature_layout layout;
   struct d3d12_cache_rsig_layout pure;
   struct d3d12_cache_rsig_parameter *params = NULL;
   struct d3d12_cache_rsig_range *ranges = NULL;
   struct d3d12_cache_rsig_sampler *samplers = NULL;
   uint64_t num_ranges = 0;
   bool ok = false;
   UINT i, r, n;

   if (root_signature == NULL || out_hash == NULL)
      return false;

   d3d12_root_signature_get_layout(root_signature, &layout);
   if (layout.num_parameters > D3D12_CACHE_RSIG_MAX_PARAMETERS ||
       layout.num_static_samplers > D3D12_RSIG_MAX_STATIC_SAMPLERS)
      return false;

   /* 范围表是扁平的：先按参数个数累出总范围数，再一张表放全部范围。根签名在
    * 建立时已核过个数，这里仍按 64 位累加，损坏的布局不会把长度算回绕。 */
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *p =
         d3d12_root_signature_parameter(root_signature, i);

      if (p == NULL)
         return false;
      if (p->type == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
         num_ranges += (uint64_t)p->u.table.num_ranges;
   }
   if (num_ranges > SIZE_MAX / sizeof(struct d3d12_cache_rsig_range))
      return false;

   if (layout.num_parameters > 0) {
      params = HeapAlloc(GetProcessHeap(), 0,
                         (SIZE_T)layout.num_parameters * sizeof(*params));
      if (params == NULL)
         goto out;
   }
   if (num_ranges > 0) {
      ranges = HeapAlloc(GetProcessHeap(), 0,
                         (SIZE_T)num_ranges * sizeof(*ranges));
      if (ranges == NULL)
         goto out;
   }
   if (layout.num_static_samplers > 0) {
      samplers = HeapAlloc(
         GetProcessHeap(), 0,
         (SIZE_T)layout.num_static_samplers * sizeof(*samplers));
      if (samplers == NULL)
         goto out;
   }

   /* 三张表逐字段复制：字段名两边相同、宽度相同，见 d3d12_cache_rules.h 的
    * 说明。联合体未用的一组在这里写 0，哈希只按 type 取用对应的一组。 */
   memset(&pure, 0, sizeof(pure));
   pure.version = layout.version;
   pure.node_mask = layout.node_mask;
   pure.flags = (UINT)layout.flags;
   pure.num_static_samplers = layout.num_static_samplers;
   pure.push_constant_dwords = layout.push_constant_dwords;
   pure.num_parameters = layout.num_parameters;
   n = 0;
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *p =
         d3d12_root_signature_parameter(root_signature, i);

      if (p == NULL)
         goto out;
      memset(&params[i], 0, sizeof(params[i]));
      params[i].type = (UINT)p->type;
      params[i].visibility = (UINT)p->visibility;
      params[i].push_constant_offset = p->push_constant_offset;
      params[i].dwords = p->dwords;
      params[i].u.table.num_ranges = p->u.table.num_ranges;
      params[i].u.table.first_range = p->u.table.first_range;
      params[i].u.table.num_descriptors = p->u.table.num_descriptors;
      params[i].u.constants.shader_register = p->u.constants.shader_register;
      params[i].u.constants.register_space = p->u.constants.register_space;
      params[i].u.constants.num_32bit_values = p->u.constants.num_32bit_values;
      params[i].u.descriptor.shader_register = p->u.descriptor.shader_register;
      params[i].u.descriptor.register_space = p->u.descriptor.register_space;
      params[i].u.descriptor.flags = (UINT)p->u.descriptor.flags;

      for (r = 0; r < p->u.table.num_ranges; r++) {
         const struct d3d12_rsig_range *range =
            d3d12_root_signature_parameter_range(root_signature, i, r);

         if (range == NULL)
            goto out;
         ranges[n].type = (UINT)range->type;
         ranges[n].num_descriptors = range->num_descriptors;
         ranges[n].base_shader_register = range->base_shader_register;
         ranges[n].register_space = range->register_space;
         ranges[n].flags = (UINT)range->flags;
         ranges[n].table_offset = range->table_offset;
         n++;
      }
   }
   for (i = 0; i < layout.num_static_samplers; i++) {
      const D3D12DDI_STATIC_SAMPLER_0100 *s =
         d3d12_root_signature_static_sampler(root_signature, i);

      if (s == NULL)
         goto out;
      samplers[i].shader_register = s->ShaderRegister;
      samplers[i].register_space = s->RegisterSpace;
      samplers[i].visibility = (UINT)s->ShaderVisibility;
   }

   pure.parameters = params;
   pure.num_ranges = n;
   pure.ranges = ranges;
   pure.samplers = samplers;
   *out_hash = d3d12_cache_rsig_hash(&pure);
   ok = true;

out:
   if (samplers != NULL)
      HeapFree(GetProcessHeap(), 0, samplers);
   if (ranges != NULL)
      HeapFree(GetProcessHeap(), 0, ranges);
   if (params != NULL)
      HeapFree(GetProcessHeap(), 0, params);
   return ok;
}

/* 从读回（反序列化）的着色器对象取回编译摘要：经后端表的 shader_cache_info
 * 一项，前端不读 PanVK 的着色器结构。后端表或这一项缺席、或后端交回失败时写一
 * 行原因（同一原因只写第一次）并返回假，调用方按未命中处理。 */
static bool
pipeline_cached_shader_info(struct d3d12_device *dev, void *shader,
                            struct d3d12_device_shader_info *out)
{
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->shader->shader_cache_info == NULL) {
      d3d12_log_once("pfnCreatePipelineState", "shader cache: no summary entry",
                     "pfnCreatePipelineState: device %p cannot read the summary "
                     "of the cached shader %p (backend %p, shader_cache_info "
                     "entry %s); the entry is treated as a cache miss",
                     (void *)dev, shader, (const void *)dev->backend,
                     dev->backend != NULL &&
                            dev->backend->shader->shader_cache_info != NULL
                        ? "present"
                        : "missing");
      return false;
   }
   if (dev->backend->shader->shader_cache_info(dev, shader, out) != S_OK) {
      d3d12_log_once("pfnCreatePipelineState", "shader cache: summary failed",
                     "pfnCreatePipelineState: device %p cannot read the summary "
                     "of the cached shader %p; the entry is treated as a cache "
                     "miss",
                     (void *)dev, shader);
      return false;
   }
   return true;
}

/* 建计算管线时按运行时的 LibraryReference 从管线库取着色器。库条目
 * 存在、只有计算一段、且那一阶段的键与本管线要用的键逐字节相同，才算命中：反序
 * 列化条目的字节，摘要由后端表的 shader_cache_info 取回。取不到、
 * 阶段不符、键不同或反序列化失败时写一行原因（库句柄、下标、哪一段、键前 8 字节）
 * 并回假，调用方照普通建管线翻译与编译。库句柄为空时不写原因、也不取条目。 */
static bool
pipeline_library_compute_shader(struct d3d12_device *dev, void *pso,
                                const D3D12DDI_LIBRARY_REFERENCE_0010 *ref,
                                const struct d3d12_cache_key *key,
                                const char *key_text, void **out_shader,
                                struct d3d12_device_shader_info *out_info)
{
   struct d3d12_pipeline_library_entry_info entry;
   const void *library = ref->hLibrary.pDrvPrivate;
   void *shader = NULL;
   HRESULT hr;
   char entry_key_text[D3D12_PIPELINE_CACHE_KEY_TEXT_MAX];

   if (library == NULL)
      return false;

   if (!d3d12_pipeline_library_get_entry(library, ref->PipelineIndex, &entry)) {
      d3d12_log_once("pfnCreatePipelineState", "pipeline library: no entry",
                     "pfnCreatePipelineState: pipeline state %p: "
                     "LibraryReference.hLibrary=%p PipelineIndex=%u has no entry "
                     "in the %u-entry library, stage compute key %s; the library "
                     "stores pipeline states by PipelineIndex, so the pipeline "
                     "state is translated and compiled as before",
                     pso, library, (unsigned)ref->PipelineIndex,
                     d3d12_pipeline_library_entry_count(library), key_text);
      return false;
   }
   if (entry.stage_count != 1u ||
       entry.stages[0].stage != D3D12_CACHE_STAGE_NONE) {
      d3d12_log_once("pfnCreatePipelineState",
                     "pipeline library: compute stage missing",
                     "pfnCreatePipelineState: pipeline state %p: "
                     "LibraryReference.hLibrary=%p PipelineIndex=%u has %u "
                     "stage(s) and the first stage id is %u, a compute entry "
                     "carries one stage with id %u, stage compute key %s; the "
                     "pipeline state is translated and compiled as before",
                     pso, library, (unsigned)ref->PipelineIndex,
                     entry.stage_count, entry.stage_count > 0
                                            ? entry.stages[0].stage
                                            : 0u,
                     D3D12_CACHE_STAGE_NONE, key_text);
      return false;
   }
   entry_key_text[0] = '\0';
   d3d12_pipeline_cache_key_text(entry.stages[0].key, entry_key_text,
                                 sizeof(entry_key_text));
   if (!d3d12_cache_key_equal(entry.stages[0].key, key)) {
      d3d12_log_once("pfnCreatePipelineState",
                     "pipeline library: compute key mismatch",
                     "pfnCreatePipelineState: pipeline state %p: "
                     "LibraryReference.hLibrary=%p PipelineIndex=%u stage "
                     "compute key %s does not match the entry key %s; the "
                     "pipeline state is translated and compiled as before",
                     pso, library, (unsigned)ref->PipelineIndex, key_text,
                     entry_key_text);
      return false;
   }

   /* 读回经后端表的 shader_deserialize（d3d12_shader_backend.h）；表项为空（不带 PanVK
    * 的档）时与反序列化失败同样处理。 */
   if (dev->backend != NULL && dev->backend->shader->shader_deserialize != NULL)
      hr = dev->backend->shader->shader_deserialize(dev, entry.stages[0].data,
                                            entry.stages[0].size, &shader);
   else
      hr = E_FAIL;
   if (FAILED(hr) || shader == NULL) {
      d3d12_log_once("pfnCreatePipelineState",
                     "pipeline library: deserialize failed",
                     "pfnCreatePipelineState: pipeline state %p: "
                     "LibraryReference.hLibrary=%p PipelineIndex=%u stage "
                     "compute payload %zu bytes with key %s did not deserialize "
                     "(HRESULT 0x%08lx), device %p; the pipeline state is "
                     "translated and compiled as before",
                     pso, library, (unsigned)ref->PipelineIndex,
                     entry.stages[0].size, key_text, (unsigned long)hr,
                     (void *)dev);
      return false;
   }
   if (!pipeline_cached_shader_info(dev, shader, out_info)) {
      if (dev->backend != NULL && dev->backend->shader->shader_destroy != NULL) {
         dev->backend->shader->shader_destroy(dev, shader);
      } else {
         d3d12_log_once("pfnCreatePipelineState",
                        "pipeline library: no shader destroy",
                        "pfnCreatePipelineState: pipeline state %p cannot "
                        "release the library shader %p after the summary is "
                        "unavailable: the backend of device %p has no shader "
                        "destroy entry, the GPU memory stays allocated",
                        pso, shader, (void *)dev);
      }
      return false;
   }
   *out_shader = shader;
   return true;
}

/* 校验参数结构。接受时填 out 并返回 S_OK；拒绝时填 reason 与 key（这一类拒绝的
 * 原因键，字符串常量）并返回错误码。两个入口用同一份判断，拒绝的条件与码不会
 * 在两处走样。调用前 pipeline_route 已确认有计算着色器而没有顶点着色器。 */
static HRESULT
pipeline_check(const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
               struct d3d12_pipeline_checked *out, char *reason,
               size_t reason_size, const char **key)
{
   char handles[192];
   unsigned count;
   HRESULT hr;

   *key = "arguments";
   if (args == NULL) {
      snprintf(reason, reason_size, "pArgs is NULL");
      return E_INVALIDARG;
   }

   hr = d3d12_pipeline_check_common(args, reason, reason_size, key);
   if (hr != S_OK)
      return hr;

   count = d3d12_pipeline_shader_handles(args, true, handles, sizeof(handles));
   *key = "graphics shaders";
   if (count != 0) {
      snprintf(reason, reason_size,
               "compute pipeline state only: %s set; graphics, mesh and "
               "amplification pipeline states are not implemented",
               handles);
      return E_NOTIMPL;
   }

   *key = "root signature";
   if (args->hRootSignature.pDrvPrivate == NULL) {
      snprintf(reason, reason_size,
               "hRootSignature is NULL, a compute pipeline state needs the "
               "root signature the shader was created with");
      return E_INVALIDARG;
   }

   /* 着色器对象只交出建成的对象的内容：句柄不对或创建被拒时取不到。 */
   *key = "compute shader object";
   memset(out, 0, sizeof(*out));
   if (!d3d12_shader_get_info(args->hComputeShader.pDrvPrivate, &out->shader)) {
      snprintf(reason, reason_size,
               "hComputeShader=%p is not a created shader object (creation "
               "was rejected, the handle is not a shader, or the object was "
               "already destroyed)",
               args->hComputeShader.pDrvPrivate);
      return E_INVALIDARG;
   }

   /* 着色器对象收 DXIL 与 DXBC 两种字节码，翻译按字节码种类选入口（见下面
    * 的翻译一步）。 */
   d3d12_root_signature_get_layout(args->hRootSignature.pDrvPrivate,
                                   &out->root_signature);
   *key = NULL;
   return S_OK;
}

uint64_t
d3d12_pipeline_now(void)
{
   LARGE_INTEGER counter;

   if (!QueryPerformanceCounter(&counter))
      return 0;
   return (uint64_t)counter.QuadPart;
}

uint64_t
d3d12_pipeline_us(uint64_t start, uint64_t end)
{
   LARGE_INTEGER freq;
   uint64_t delta;
   uint64_t ticks;

   if (end <= start || !QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0)
      return 0;
   delta = end - start;
   ticks = (uint64_t)freq.QuadPart;
   return (delta / ticks) * 1000000ull + (delta % ticks) * 1000000ull / ticks;
}

HRESULT
d3d12_pipeline_compile_hr(HRESULT hr)
{
   return hr == E_OUTOFMEMORY || hr == E_NOTIMPL ? hr : E_FAIL;
}

const char *
d3d12_pipeline_compile_hr_name(HRESULT hr)
{
   switch (d3d12_pipeline_compile_hr(hr)) {
   case E_OUTOFMEMORY:
      return "E_OUTOFMEMORY";
   case E_NOTIMPL:
      return "E_NOTIMPL";
   default:
      return "E_FAIL";
   }
}

SIZE_T APIENTRY
d3d12_pipeline_calc_private_size(
   D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *pArgs)
{
   struct d3d12_pipeline_checked checked;
   const char *key;
   char reason[D3D12_SHADER_DXIL_REASON_MAX];
   HRESULT hr;
   SIZE_T size;
   bool graphics;
   char result[32];

   memset(&checked, 0, sizeof(checked));
   reason[0] = '\0';
   hr = pipeline_route(pArgs, &graphics, reason, sizeof(reason), &key);
   if (hr == S_OK) {
      /* 图形路径的校验要查格式能力，按设备取后端表的格式项；设备句柄在这里
       * 只作标识，为空时只判有没有 Vulkan 格式。 */
      hr = graphics ? d3d12_pipeline_gfx_check(
                         hDevice.pDrvPrivate, pArgs, NULL, reason, sizeof(reason),
                         &key)
                    : pipeline_check(pArgs, &checked, reason, sizeof(reason),
                                     &key);
   }
   size = hr != S_OK ? 0 : (graphics ? d3d12_pipeline_gfx_private_size()
                                     : d3d12_pipeline_private_size());
   if (hr != S_OK) {
      /* 返回值装不下错误码：拒绝时返回 0，运行时不分配私有内存；随后的
       * pfnCreatePipelineState 用同一份判断拒绝并回同一个码。 */
      d3d12_log_once("pfnCalcPrivatePipelineStateSize", key,
                     "pfnCalcPrivatePipelineStateSize: the arguments are "
                     "rejected (%s), return 0 as the private size; "
                     "pfnCreatePipelineState rejects the same call and returns "
                     "0x%08x",
                     reason, (unsigned)hr);
   }
   snprintf(result, sizeof(result), "return %llu", (unsigned long long)size);
   d3d12_trace_pso_call("pfnCalcPrivatePipelineStateSize",
                        hDevice.pDrvPrivate, pArgs, NULL, NULL, result);
   return size;
}

HRESULT APIENTRY
d3d12_pipeline_create(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *pArgs,
                      D3D12DDI_HPIPELINESTATE hPipelineState,
                      D3D12DDI_HRTPIPELINESTATE hRTPipelineState)
{
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_pipeline *pso = hPipelineState.pDrvPrivate;
   struct d3d12_pipeline_checked checked;
   struct d3d12_shader_dxil_output translated;
   struct d3d12_dxil_program program;
   struct d3d12_dxil_limits limits;
   struct d3d12_device_shader_info compiled;
   struct d3d12_cache_key cache_key;
   struct d3d12_cache_key_input key_input;
   struct d3d12_cache_key *cache_key_store = NULL;
   const struct d3d12_root_signature *root_signature;
   void *panvk_shader = NULL;
   const char *reason;
   const char *key;
   HRESULT hr;
   uint64_t t0, t1, t1_translate, t2, rsig_hash;
   unsigned push_bytes;
   unsigned sm_major, sm_minor;
   const char *bytecode_text;
   const char *bytecode_name;
   bool graphics;
   bool cache_usable = false;
   bool cache_hit = false;
   bool library_hit = false;
   char reason_text[D3D12_SHADER_DXIL_REASON_MAX];
   char hash[33];
   char key_text[D3D12_PIPELINE_CACHE_KEY_TEXT_MAX];

   memset(&checked, 0, sizeof(checked));
   memset(&translated, 0, sizeof(translated));
   memset(&compiled, 0, sizeof(compiled));
   memset(hash, 0, sizeof(hash));
   reason_text[0] = '\0';
   hash[0] = '\0';
   key_text[0] = '\0';
   /* 缓存命中时三段计时都不走，建成行里的两个微秒数取 0。 */
   t0 = t1 = t1_translate = t2 = 0;

   d3d12_trace_pso_call("pfnCreatePipelineState", dev, pArgs, &hPipelineState,
                        &hRTPipelineState, NULL);

   if (dev == NULL) {
      d3d12_log_once("pfnCreatePipelineState", "null device",
                     "pfnCreatePipelineState: invalid argument: hDevice is "
                     "NULL, pipeline state %p, return E_FAIL (0x80004005); no "
                     "object is built and no count changes",
                     (void *)pso);
      return E_FAIL;
   }
   if (pso == NULL) {
      d3d12_log_once("pfnCreatePipelineState", "null private memory",
                     "pfnCreatePipelineState: invalid argument: "
                     "hPipelineState.pDrvPrivate is NULL, device %p, E_INVALIDARG "
                     "(0x80070057) returned to the runtime",
                     (void *)dev);
      return E_INVALIDARG;
   }

   hr = pipeline_route(pArgs, &graphics, reason_text, sizeof(reason_text), &key);
   if (hr != S_OK) {
      d3d12_log_once("pfnCreatePipelineState", key,
                     "pfnCreatePipelineState: pipeline state %p rejected: %s, "
                     "device %p, hComputeShader=%p, hVertexShader=%p, return "
                     "0x%08x; nothing is translated and no count changes",
                     (void *)pso, reason_text, (void *)dev,
                     pArgs != NULL ? pArgs->hComputeShader.pDrvPrivate : NULL,
                     pArgs != NULL ? pArgs->hVertexShader.pDrvPrivate : NULL,
                     (unsigned)hr);
      return hr;
   }
   if (graphics)
      return d3d12_pipeline_gfx_create(dev, pArgs, pso, hRTPipelineState);

   hr = pipeline_check(pArgs, &checked, reason_text, sizeof(reason_text), &key);
   if (hr != S_OK) {
      d3d12_log_once("pfnCreatePipelineState", key,
                     "pfnCreatePipelineState: pipeline state %p rejected: %s, "
                     "device %p, hComputeShader=%p, hRootSignature=%p, return "
                     "0x%08x; nothing is translated and no count changes",
                     (void *)pso, reason_text, (void *)dev,
                     pArgs != NULL ? pArgs->hComputeShader.pDrvPrivate : NULL,
                     pArgs != NULL ? pArgs->hRootSignature.pDrvPrivate : NULL,
                     (unsigned)hr);
      return hr;
   }

   /* 两位图形专用的旗标在计算管线上没有意义，只写一行。 */
   if (((unsigned)pArgs->Flags & D3D12_PIPELINE_GRAPHICS_FLAGS) != 0) {
      d3d12_log_once("pfnCreatePipelineState", "graphics flags",
                     "pfnCreatePipelineState: pipeline state %p Flags=0x%x "
                     "(graphics-only bits: 0x4 dynamic depth bias, 0x8 dynamic "
                     "index buffer strip cut), the bits are recorded and "
                     "ignored on a compute pipeline state",
                     (void *)pso, (unsigned)pArgs->Flags);
   }
   if (checked.shader.flags != 0) {
      d3d12_log_once("pfnCreatePipelineState", "shader flags",
                     "pfnCreatePipelineState: pipeline state %p: shader "
                     "Flags=0x%x (known flags are 0x1 shader tracing and 0x2 "
                     "disable optimization), the flags are recorded and "
                     "ignored",
                     (void *)pso, (unsigned)checked.shader.flags);
   }

   d3d12_pipeline_hash_text(&checked.shader.hash, hash, sizeof(hash));

   /* 日志里的程序版本与字节码种类：DXIL 一律 SM 6.0（运行时只交 6.x 的位码）；
    * DXBC 取版本令牌的模型（主版本在位 7:4、次版本在位 3:0），并按做法另写
    * bytecode=DXBC。两处都只进日志。 */
   if (checked.shader.bytecode == D3D12_DXBC_BYTECODE_DXBC) {
      sm_major = (checked.shader.program_version >> 4) & 0xfu;
      sm_minor = checked.shader.program_version & 0xfu;
      bytecode_text = ", bytecode=DXBC";
      bytecode_name = "DXBC";
   } else {
      sm_major = 6u;
      sm_minor = 0u;
      bytecode_text = "";
      bytecode_name = "DXIL";
   }

   /* 从着色器对象里的代码副本重新读出程序：着色器创建时已按同一份判断接受过，
    * 这里失败说明对象的内容不对，按翻译失败处理。 */
   reason = d3d12_dxil_program_read(checked.shader.code, checked.shader.code_size,
                                    D3D12_DXIL_SHADER_COMPUTE,
                                    checked.shader.hash.Hash, &program);
   if (reason != NULL) {
      d3d12_log_once("pfnCreatePipelineState", "translate failed: program",
                     "pfnCreatePipelineState: translate failed: %s, pipeline "
                     "state %p, hComputeShader=%p, hash %s, E_INVALIDARG "
                     "(0x80070057) returned to the runtime",
                     reason, (void *)pso,
                     pArgs->hComputeShader.pDrvPrivate, hash);
      return E_INVALIDARG;
   }

   root_signature = pArgs->hRootSignature.pDrvPrivate;

   /* 编译之前先算键、查缓存。键的六部分按 d3d12_cache_rules.h 的
    * 次序拼：ShaderCodeHash 与字节码长度取自着色器对象，根签名布局的哈希按全量
    * 布局算，计算着色器没有图形阶段的变体键（阶段记 0xFF），编译器标识取本档的
    * 构建串与翻译库版本。布局的哈希算不出来（分配失败）时键仍按哈希 0 拼出并存
    * 进对象（只供同一进程内的比对），但不查缓存、不存缓存。 */
   memset(&key_input, 0, sizeof(key_input));
   d3d12_shader_cache_key_input(&checked.shader, &key_input);
   key_input.gfx_key = NULL;
   d3d12_cache_compiler_id_init(&key_input.compiler);
   {
      bool hash_ok = d3d12_pipeline_cache_root_signature_hash(root_signature,
                                                              &rsig_hash);

      if (hash_ok)
         key_input.root_signature_hash = rsig_hash;
      else
         d3d12_log_once("pfnCreatePipelineState",
                        "shader cache: no root signature hash",
                        "pfnCreatePipelineState: pipeline state %p: the root "
                        "signature %p layout cannot be hashed (out of memory), "
                        "the shader cache is skipped for this creation; the "
                        "pipeline state is translated and compiled as before",
                        (void *)pso, (void *)root_signature);
      /* 资源管理器没启用缓存时不查也不存，也不写命中与未命中行：编译路径与
       * 接入缓存之前逐条相同（键仍拼出并存进对象，供管线库比对）。 */
      cache_usable = hash_ok && dev->shader_cache_enabled;
   }
   d3d12_cache_key_make(&cache_key, &key_input);
   d3d12_pipeline_cache_key_text(&cache_key, key_text, sizeof(key_text));

   /* 运行时的 LibraryReference 指向管线库里的条目。先按下标取条目、
    * 核计算阶段（一段、阶段号 0xFF）与键；命中时反序列化条目的字节并补回摘要，
    * 跳过翻译与编译。取不到、键不同或反序列化失败时写一行原因（库句柄、下标、
    * 哪一段、键前 8 字节），照普通建管线编译。 */
   if (pArgs->LibraryReference.hLibrary.pDrvPrivate != NULL) {
      if (pipeline_library_compute_shader(dev, pso, &pArgs->LibraryReference,
                                          &cache_key, key_text, &panvk_shader,
                                          &compiled)) {
         d3d12_log("pipeline library hit: stage compute key %s", key_text);
         cache_hit = true;
         library_hit = true;
      }
   }

   /* 管线库已经交回着色器时不再查运行时的缓存：那一份就是本管线要用的着色器。 */
   if (cache_usable && !library_hit) {
      void *cached_shader = NULL;

      if (d3d12_shader_cache_lookup(dev, hRTPipelineState, &cache_key,
                                    &cached_shader)) {
         /* 命中行在摘要取回成功之后才写：摘要取不回时这个条目不能用，下面按
          * 未命中仍然编译，写 miss 行，不留"命中却没有 miss"的假象。 */
         if (pipeline_cached_shader_info(dev, cached_shader, &compiled)) {
            d3d12_log_first_n("shader cache", "compute hit",
                              "shader cache hit: stage compute key %s", key_text);
            panvk_shader = cached_shader;
            cache_hit = true;
         } else {
            d3d12_log_first_n("shader cache", "compute miss",
                              "shader cache miss: stage compute key %s", key_text);
            /* 摘要取不回时这个条目不能用：交回后端，按未命中仍然编译。查询时
             * 已计的一次命中移到未命中，汇总行的命中数只含真正换用的着色器。 */
            d3d12_shader_cache_note_hits_discarded(dev, 1u, false);
            /* 这份值查验通过却没有用上：0118 版调一次未用回调。 */
            d3d12_shader_cache_note_value_unused(dev, hRTPipelineState,
                                                 &cache_key);
            if (dev->backend != NULL && dev->backend->shader->shader_destroy != NULL) {
               dev->backend->shader->shader_destroy(dev, cached_shader);
            } else {
               d3d12_log_once("pfnCreatePipelineState",
                              "shader cache: no shader destroy",
                              "pfnCreatePipelineState: pipeline state %p "
                              "cannot release the cached shader %p after the "
                              "summary is unavailable: the backend of device %p "
                              "has no shader destroy entry, the GPU memory stays "
                              "allocated",
                              (void *)pso, cached_shader, (void *)dev);
            }
         }
      } else {
         d3d12_log_first_n("shader cache", "compute miss",
                           "shader cache miss: stage compute key %s", key_text);
      }
   }

   if (!cache_hit) {
      t0 = d3d12_pipeline_now();
      /* 翻译按着色器对象的字节码种类选入口：DXIL 用带设备能力的
       * d3d12_shader_dxil_translate_caps，DXBC 令牌流用 d3d12_shader_dxbc_translate
       * （后者另要两组签名条目合成容器）。两个入口之后的根签名设置与结果提取完全
       * 相同；设备上判定的着色器能力（d3d12_device_shader_caps）决定 DXIL 一侧原生
       * 16 位、8 位点积与反规格化保留三个翻译选项，DXBC 一侧不带能力。 */
      if (checked.shader.bytecode == D3D12_DXBC_BYTECODE_DXBC)
         reason = d3d12_shader_dxbc_translate(&program, &checked.shader,
                                              root_signature, &translated);
      else
         reason = d3d12_shader_dxil_translate_caps(
            &program, root_signature, d3d12_device_shader_caps(dev),
            &translated);
      t1_translate = d3d12_pipeline_now();
      if (reason != NULL) {
         d3d12_log_once("pfnCreatePipelineState", "translate failed",
                        "pfnCreatePipelineState: translate failed: %s, "
                        "pipeline state %p, hComputeShader=%p, "
                        "hRootSignature=%p, hash %s, translate %llu us, "
                        "E_INVALIDARG (0x80070057) returned to the runtime",
                        reason, (void *)pso,
                        pArgs->hComputeShader.pDrvPrivate,
                        pArgs->hRootSignature.pDrvPrivate, hash,
                        (unsigned long long)d3d12_pipeline_us(t0, t1_translate));
         d3d12_shader_dxil_output_free(&translated);
         return E_INVALIDARG;
      }

      /* 工作组的三个维度与乘积先判一次：翻译结果里的取值就是着色器的 numthreads，
       * 超限时不必再编译。共享内存字节数要等编译结果，编译之后再判一次。 */
      if (d3d12_dxil_program_check_limits(translated.workgroup_x,
                                          translated.workgroup_y,
                                          translated.workgroup_z, 0,
                                          &limits) != NULL) {
         d3d12_log_once("pfnCreatePipelineState", "workgroup limits",
                        "pfnCreatePipelineState: pipeline state %p rejected: "
                        "%s, hash %s, hComputeShader=%p, E_INVALIDARG "
                        "(0x80070057) returned to the runtime; nothing is "
                        "compiled and no count changes",
                        (void *)pso, limits.reason, hash,
                        pArgs->hComputeShader.pDrvPrivate);
         d3d12_shader_dxil_output_free(&translated);
         return E_INVALIDARG;
      }

      if (dev->backend == NULL || dev->backend->shader->shader_compile == NULL) {
         d3d12_log_once("pfnCreatePipelineState", "no shader compiler",
                        "pfnCreatePipelineState: device %p has no shader "
                        "compiler (backend is %p), pipeline state %p, SPIR-V "
                        "%llu bytes, E_FAIL (0x80004005) returned to the "
                        "runtime",
                        (void *)dev, (const void *)dev->backend, (void *)pso,
                        (unsigned long long)translated.spirv_size);
         d3d12_shader_dxil_output_free(&translated);
         return E_FAIL;
      }

      push_bytes = checked.root_signature.push_constant_dwords * 4u;
      t1 = d3d12_pipeline_now();
      /* 编译入口接收的是 SPIR-V 码流里的入口点名字（d3d12_device.h"设备后端"一段
       * 着色器一节写的 shader_compile 的约定，vk_spirv_to_nir 按它在码流里查找）：翻译库写码流时
       * 一律写 main（D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT，依据见该宏）。
       * translated.entry_point 是 DXIL 一侧的名字，可以与码流里的不同，
       * 仅写入日志。 */
      hr = dev->backend->shader->shader_compile(dev, translated.spirv,
                                        translated.spirv_size,
                                        D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT,
                                        push_bytes, &panvk_shader, &compiled);
      t2 = d3d12_pipeline_now();
      if (hr != S_OK) {
         d3d12_log_once("pfnCreatePipelineState", "compile failed",
                        "pfnCreatePipelineState: compile failed: the shader "
                        "compiler returned 0x%08x, pipeline state %p, "
                        "hComputeShader=%p, entry point \"%s\" (%s), SPIR-V "
                        "entry \"%s\", SPIR-V %llu bytes, push %u dwords, "
                        "compile %llu us, return %s (0x%08x)",
                        (unsigned)hr, (void *)pso,
                        pArgs->hComputeShader.pDrvPrivate,
                        translated.entry_point != NULL
                           ? translated.entry_point
                           : "(none)",
                        bytecode_name,
                        D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT,
                        (unsigned long long)translated.spirv_size,
                        checked.root_signature.push_constant_dwords,
                        (unsigned long long)d3d12_pipeline_us(t1, t2),
                        d3d12_pipeline_compile_hr_name(hr),
                        (unsigned)d3d12_pipeline_compile_hr(hr));
         d3d12_shader_dxil_output_free(&translated);
         return d3d12_pipeline_compile_hr(hr);
      }
   }

   /* 编译结果里的工作组与共享内存同样判上限：DXIL 的 numthreads 在编译前判过
    * 一次，PanVK 编出来的取值在编译后再判一次（缓存命中时是读回的着色器里带着
    * 的同一份取值），任一处超限都拒绝。判不过时按相反次序收尾：先把编译结果交回
    * 后端，再放掉 SPIR-V，设备上不留半个对象。 */
   if (d3d12_dxil_program_check_limits(compiled.workgroup_x, compiled.workgroup_y,
                                       compiled.workgroup_z,
                                       compiled.shared_size, &limits) != NULL) {
      if (dev->backend->shader->shader_destroy != NULL) {
         dev->backend->shader->shader_destroy(dev, panvk_shader);
      } else {
         d3d12_log_once("pfnCreatePipelineState", "no shader destroy",
                        "pfnCreatePipelineState: pipeline state %p cannot "
                        "release the compiled shader %p: the backend of device "
                        "%p has no shader destroy entry, the GPU memory stays "
                        "allocated",
                        (void *)pso, panvk_shader, (void *)dev);
      }
      d3d12_log_once("pfnCreatePipelineState", "limits after compile",
                     "pfnCreatePipelineState: pipeline state %p rejected after "
                     "compile: %s, hash %s, hComputeShader=%p, entry point "
                     "\"%s\" (%s), SPIR-V entry \"%s\", binary %u bytes, "
                     "E_INVALIDARG (0x80070057) returned to the runtime; the "
                     "compiled shader is released and no count changes",
                     (void *)pso, limits.reason, hash,
                     pArgs->hComputeShader.pDrvPrivate,
                     translated.entry_point != NULL ? translated.entry_point
                                                    : "(none)",
                     bytecode_name,
                     D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT,
                     compiled.binary_size);
      d3d12_shader_dxil_output_free(&translated);
      return E_INVALIDARG;
   }
   d3d12_shader_dxil_output_free(&translated);

   /* 未命中时，全部校验都过了才存。存失败只写一行原因，不影响
    * 建成，也不影响本次用这个刚编出的着色器。 */
   if (cache_usable && !cache_hit)
      d3d12_shader_cache_store(dev, hRTPipelineState, &cache_key, panvk_shader);

   /* 键的副本存进对象（堆上，局部的键在返回前失效）。分配失败时不建对象，先把
    * 编译结果交回后端：与"内存不足返回 E_OUTOFMEMORY"同一口径。 */
   cache_key_store = HeapAlloc(GetProcessHeap(), 0, sizeof(*cache_key_store));
   if (cache_key_store == NULL) {
      if (dev->backend != NULL && dev->backend->shader->shader_destroy != NULL) {
         dev->backend->shader->shader_destroy(dev, panvk_shader);
      } else {
         d3d12_log_once("pfnCreatePipelineState", "no shader destroy",
                        "pfnCreatePipelineState: pipeline state %p cannot "
                        "release the compiled shader %p: the backend of device "
                        "%p has no shader destroy entry, the GPU memory stays "
                        "allocated",
                        (void *)pso, panvk_shader, (void *)dev);
      }
      d3d12_log_once("pfnCreatePipelineState", "no cache key memory",
                     "pfnCreatePipelineState: pipeline state %p cannot "
                     "allocate the %llu-byte cache key, the compiled shader is "
                     "released, E_OUTOFMEMORY (0x8007000e) returned to the "
                     "runtime; no count changes",
                     (void *)pso,
                     (unsigned long long)sizeof(*cache_key_store));
      return E_OUTOFMEMORY;
   }
   *cache_key_store = cache_key;

   /* 编译结果拿到了：清零对象、记下摘要与不透明指针。私有内存由运行时给，
    * 大小是 pfnCalcPrivatePipelineStateSize 的返回值。 */
   memset(pso, 0, d3d12_pipeline_private_size());
   pso->magic = D3D12_PIPELINE_MAGIC;
   pso->program_version = checked.shader.program_version;
   pso->hash = checked.shader.hash;
   pso->workgroup[0] = compiled.workgroup_x;
   pso->workgroup[1] = compiled.workgroup_y;
   pso->workgroup[2] = compiled.workgroup_z;
   pso->shared_size = compiled.shared_size;
   pso->binary_size = compiled.binary_size;
   pso->push_constant_dwords = checked.root_signature.push_constant_dwords;
   pso->root_signature = (struct d3d12_pipeline_root_signature){
      .version = checked.root_signature.version,
      .num_parameters = checked.root_signature.num_parameters,
      .num_static_samplers = checked.root_signature.num_static_samplers,
      .push_constant_dwords = checked.root_signature.push_constant_dwords,
   };
   pso->panvk_shader = panvk_shader;
   pso->device = dev;
   pso->cache_key = cache_key_store;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_PIPELINE_STATE, 1);

   /* 资源计数的四项由翻译时的映射回调累计，不在序列化的着色器里：缓存命中时
    * 没有翻译，这几项取不回（不从别处凑数），命中行的这一整段不写。未命中路径
    * 的行与接入缓存之前逐字相同。两种写法共用一个键，本进程前 8 个写关键行，
    * 之后详细开关下写详细行、关闭时只计数（d3d12_log_first_n）。 */
   if (cache_hit) {
      d3d12_log_first_n("pfnCreatePipelineState", "compute pso",
                        "pfnCreatePipelineState: pipeline state %p created: CS sm %u.%u%s, "
                        "hash %s, workgroup %ux%ux%u, shared %u bytes, binary %u bytes, "
                        "push %u dwords, translate %llu us, compile %llu us%s",
                        (void *)pso, sm_major, sm_minor, bytecode_text, hash,
                        pso->workgroup[0], pso->workgroup[1], pso->workgroup[2],
                        pso->shared_size, pso->binary_size,
                        pso->push_constant_dwords,
                        (unsigned long long)d3d12_pipeline_us(t0, t1_translate),
                        (unsigned long long)d3d12_pipeline_us(t1, t2),
                        library_hit ? ", pipeline library hit" : ", shader cache hit");
   } else {
      d3d12_log_first_n("pfnCreatePipelineState", "compute pso",
                        "pfnCreatePipelineState: pipeline state %p created: CS sm %u.%u%s, "
                        "hash %s, workgroup %ux%ux%u, shared %u bytes, binary %u bytes, "
                        "push %u dwords, resources srv=%u uav=%u cbv=%u sampler=%u, "
                        "translate %llu us, compile %llu us",
                        (void *)pso, sm_major, sm_minor, bytecode_text, hash,
                        pso->workgroup[0], pso->workgroup[1], pso->workgroup[2],
                        pso->shared_size, pso->binary_size,
                        pso->push_constant_dwords, translated.srv, translated.uav,
                        translated.cbv, translated.sampler,
                        (unsigned long long)d3d12_pipeline_us(t0, t1_translate),
                        (unsigned long long)d3d12_pipeline_us(t1, t2));
   }
   return S_OK;
}

VOID APIENTRY
d3d12_pipeline_destroy(D3D12DDI_HDEVICE hDevice,
                       D3D12DDI_HPIPELINESTATE hPipelineState)
{
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_pipeline *pso = hPipelineState.pDrvPrivate;

   d3d12_trace_destroy_call("pfnDestroyPipelineState", dev, "hPipelineState",
                            pso);
   if (pso == NULL) {
      d3d12_log_once("pfnDestroyPipelineState", "null handle",
                     "pfnDestroyPipelineState: invalid argument: "
                     "hPipelineState is NULL, nothing is released");
      return;
   }
   /* 两种对象都在头部放建成标记，按标记选销毁路径：图形对象的两段 PanVK 着色器
    * 成对交回后端，计算对象交回它的一个。 */
   if (pso->magic == D3D12_PIPELINE_GFX_MAGIC) {
      d3d12_pipeline_gfx_destroy(dev, pso);
      return;
   }
   if (pso->magic != D3D12_PIPELINE_MAGIC) {
      d3d12_log_once("pfnDestroyPipelineState", "not created",
                     "pfnDestroyPipelineState: pipeline state %p has no created "
                     "marker (magic=0x%08x), the creation did not succeed and "
                     "nothing is released",
                     (void *)pso, pso->magic);
      return;
   }

   /* 先交回 PanVK 的着色器对象：它持有内部逻辑设备上的 GPU 内存，后端的销毁
    * 入口是不可逆的那一步；随后减计数并清标记。 */
   if (pso->panvk_shader != NULL) {
      if (pso->device != NULL && pso->device->backend != NULL &&
          pso->device->backend->shader->shader_destroy != NULL) {
         pso->device->backend->shader->shader_destroy(pso->device, pso->panvk_shader);
      } else {
         d3d12_log_once("pfnDestroyPipelineState", "no shader destroy",
                        "pfnDestroyPipelineState: pipeline state %p cannot "
                        "release the compiled shader %p: the backend of device "
                        "%p has no shader destroy entry, the GPU memory stays "
                        "allocated",
                        (void *)pso, pso->panvk_shader, (void *)pso->device);
      }
      pso->panvk_shader = NULL;
   }
   /* 缓存键的副本是本对象自己的分配，与着色器无关，随后释放。 */
   if (pso->cache_key != NULL) {
      HeapFree(GetProcessHeap(), 0, pso->cache_key);
      pso->cache_key = NULL;
   }
   d3d12_device_live_remove(pso->device, D3D12_DEVICE_LIVE_PIPELINE_STATE, 1);
   pso->magic = 0;
}

bool
d3d12_pipeline_get_info(const struct d3d12_pipeline *pipeline,
                        struct d3d12_pipeline_info *out)
{
   if (pipeline == NULL || out == NULL ||
       pipeline->magic != D3D12_PIPELINE_MAGIC)
      return false;
   out->program_version = pipeline->program_version;
   out->hash = pipeline->hash;
   out->workgroup[0] = pipeline->workgroup[0];
   out->workgroup[1] = pipeline->workgroup[1];
   out->workgroup[2] = pipeline->workgroup[2];
   out->shared_size = pipeline->shared_size;
   out->binary_size = pipeline->binary_size;
   out->push_constant_dwords = pipeline->push_constant_dwords;
   out->root_signature = pipeline->root_signature;
   return true;
}

void *
d3d12_pipeline_get_shader(const struct d3d12_pipeline *pipeline)
{
   if (pipeline == NULL || pipeline->magic != D3D12_PIPELINE_MAGIC)
      return NULL;
   return pipeline->panvk_shader;
}

bool
d3d12_pipeline_get_root_signature(const struct d3d12_pipeline *pipeline,
                                  struct d3d12_pipeline_root_signature *out)
{
   if (pipeline == NULL || out == NULL ||
       pipeline->magic != D3D12_PIPELINE_MAGIC)
      return false;
   *out = pipeline->root_signature;
   return true;
}

bool
d3d12_pipeline_get_cache_key(const struct d3d12_pipeline *pipeline,
                             struct d3d12_cache_key *out)
{
   if (pipeline == NULL || out == NULL ||
       pipeline->magic != D3D12_PIPELINE_MAGIC || pipeline->cache_key == NULL)
      return false;
   *out = *pipeline->cache_key;
   return true;
}
