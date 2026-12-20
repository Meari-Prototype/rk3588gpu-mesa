/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编译器插件的编译表：编译器对象与 pfnCompilePipelineState（模块文档
 * rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）。
 *
 * 一个编译器对象一台编译设备：pfnCreateCompiler 建一台（建之前必须已设缓存回调
 * 表，否则插件无法把编出的值交给运行时），pfnDestroyCompiler 拆掉。pfnCompilePipelineState
 * 只收编译器句柄，插件对象与缓存回调表从对象里取。
 *
 * pfnCompilePipelineState 的判定次序：
 *   1. 编译器对象的魔数（不是本模块建的对象写原因、返回 E_INVALIDARG）；
 *   2. 缓存会话句柄非空（为空时没有地方存值，返回 E_INVALIDARG）；
 *   3. ValueTypeFlags 里 OBJECT_CODE（0x1）与 METADATA（0x2）以外的位：写一行
 *      原因后忽略，因为本插件既不产调试 PDB 也不产性能数据；
 *   4. 管线状态参数非空；
 *   5. 经编译设备建出管线状态（失败时写原因、回同一个失败码，不存值）；
 *   6. 编译设备判这条管线状态不能按段存取时（带几何段、外壳与域段、流输出、视图
 *      实例化，或深度范围测试补了只有序言的片元段，d3d12_cache_pso_stages_cacheable）
 *      什么值也不存、不交键，写一行原因（同一原因只写第一次）；
 *   7. 其余管线状态每个阶段先按键查会话里是否已有值，已有值时不再
 *      存；否则按 flags 存目标代码、元数据或两者；两份都不要时（flags 为 0 或只有
 *      调试 PDB 一类位）不存值，仍交键；
 *   8. 交一次 SetObjectValueKeys，键数等于阶段数、按阶段号升序；第 6
 *      项的管线状态也交一次，键数为 0；
 *   9. 归还编译设备给出的缓冲并返回。
 *
 * 键与值与用户态驱动相同：键由驱动同一组函数拼（d3d12_cache_rules.h），目标代码
 * 是 PanVK 的序列化字节，元数据是条目头加编译器版本（d3d12_cache_metadata_write_pair）。
 * 顶点段的条目头带配对记录（种类与固化的 noperspective 掩码），取法与用户态驱动
 * 存缓存时相同（d3d12_compile_device_stage 的 pair），用户态驱动两段都命中时据此
 * 判两段能否配对。
 * 不能按段存取的管线状态不存值的原因：用户态驱动对这几类管线状态既不查也不存
 * 缓存，它们的段键从不被用户态驱动用到；顶点段的键不记后面接着几何段或细分段，
 * 插件存下的这类条目只会被同一顶点段的"顶点加像素"管线状态误命中。不交键的原因：
 * 交出的键表是运行时在协作场景里交还给驱动的那组值，这组键下
 * 没有存值；规范没有写交 0 个键是否合法，交 0 个键与"什么也不存"一致，又满足
 * "返回前调一次"。
 * 查值、存值与交键的失败只写原因，不改变本次编译的结果：管线状态已经编出，值没
 * 存进缓存只影响下一次的命中（用户态驱动存缓存失败也是这个口径）。
 *
 * 状态对象的五项在本文件：本驱动没有光线追踪与工作图，状态对象一律不建——两个
 * 大小入口返回 0、两个编译入口返回 E_NOTIMPL、销毁项空操作，各写一行原因（对象、
 * 参数与状态对象句柄）。
 *
 * 文档：D12-CACH-PLUG
 */

#include "plugin/d3d12_plugin.h"

#include <string.h>

#include "d3d12_asd.h"
#include "d3d12_cache_rules.h"
#include "d3d12_compile_device.h"

/* 本插件能存的两项值。其余位（调试 PDB、性能数据）没有可存的内容，写一行原因后
 * 忽略。 */
#define D3D12_PLUGIN_VALUE_OBJECT_CODE                                        \
   ((unsigned)D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE)
#define D3D12_PLUGIN_VALUE_METADATA                                           \
   ((unsigned)D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA)
#define D3D12_PLUGIN_VALUE_STORED                                             \
   (D3D12_PLUGIN_VALUE_OBJECT_CODE | D3D12_PLUGIN_VALUE_METADATA)

/* 从 D3D12DDI_HCOMPILER 取回编译器对象并核魔数。这三个入口只收编译器句柄，不是本
 * 模块建的对象时写一行原因并返回 NULL，不去解引用一个来路不明的指针。 */
static struct d3d12_plugin_compiler *
plugin_compiler_from_handle(D3D12DDI_HCOMPILER hCompiler, const char *entry)
{
   struct d3d12_plugin_compiler *c =
      (struct d3d12_plugin_compiler *)hCompiler.pDrvPrivate;

   if (c == NULL || c->magic != D3D12_PLUGIN_COMPILER_MAGIC) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILER_HANDLE,
         "%s: invalid argument: hCompiler %p does not point to a compiler object "
         "(magic 0x%08x, expected 0x%08x), return E_INVALIDARG (0x80070057)",
         entry, (void *)c, c != NULL ? c->magic : 0u,
         D3D12_PLUGIN_COMPILER_MAGIC);
      return NULL;
   }
   return c;
}

static SIZE_T APIENTRY
plugin_calc_private_compiler_size(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                                  const D3D12DDI_COMPILER_TARGET *pTarget,
                                  const D3D12DDI_APPLICATION_DESC *pApplicationDesc)
{
   struct d3d12_plugin *p =
      d3d12_plugin_from_handle(hCompilerDDI, "pfnCalcPrivateCompilerSize");

   if (p == NULL)
      return 0;
   /* 目标不在这里核对：大小与目标无关，核对放在 pfnCreateCompiler，拒绝的行只写
    * 一次（同一原因）。 */
   d3d12_plugin_log_verbose(
      "pfnCalcPrivateCompilerSize: plugin object %p, target %p (adapter family "
      "index %u, ABI version 0x%016llx), application desc %p: %llu bytes for one "
      "compiler object (one compile device)",
      (void *)p, (const void *)pTarget,
      pTarget != NULL ? pTarget->AdapterFamilyIndex : 0u,
      pTarget != NULL ? (unsigned long long)pTarget->ABIVersion : 0ull,
      (const void *)pApplicationDesc,
      (unsigned long long)sizeof(struct d3d12_plugin_compiler));
   return sizeof(struct d3d12_plugin_compiler);
}

static HRESULT APIENTRY
plugin_create_compiler(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                       const D3D12DDI_COMPILER_TARGET *pTarget,
                       const D3D12DDI_APPLICATION_DESC *pApplicationDesc,
                       D3D12DDI_HCOMPILER hCompiler,
                       D3D12DDI_HRTCOMPILER hRTCompiler)
{
   struct d3d12_plugin *p =
      d3d12_plugin_from_handle(hCompilerDDI, "pfnCreateCompiler");
   struct d3d12_plugin_compiler *c;
   struct d3d12_compile_device *device = NULL;
   HRESULT hr;

   if (p == NULL)
      return E_INVALIDARG;
   if (hCompiler.pDrvPrivate == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILER_ARGS,
         "pfnCreateCompiler: invalid argument: plugin object %p, compiler "
         "private memory is NULL (runtime compiler %p), return E_INVALIDARG "
         "(0x80070057)",
         (void *)p, hRTCompiler.handle);
      return E_INVALIDARG;
   }
   if (pTarget == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILER_ARGS,
         "pfnCreateCompiler: invalid argument: plugin object %p, compiler %p, "
         "pTarget is NULL (application desc %p), return E_INVALIDARG "
         "(0x80070057)",
         (void *)p, hCompiler.pDrvPrivate, (const void *)pApplicationDesc);
      return E_INVALIDARG;
   }
   if (pTarget->AdapterFamilyIndex != 0 ||
       pTarget->ABIVersion != d3d12_asd_abi_version()) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILER_FAMILY,
         "pfnCreateCompiler: invalid target: plugin object %p, compiler %p: "
         "adapter family index %u, ABI version 0x%016llx; this plugin compiles "
         "only family 0 with ABI version 0x%016llx, return E_INVALIDARG "
         "(0x80070057)",
         (void *)p, hCompiler.pDrvPrivate, pTarget->AdapterFamilyIndex,
         (unsigned long long)pTarget->ABIVersion,
         (unsigned long long)d3d12_asd_abi_version());
      return E_INVALIDARG;
   }
   /* 建编译器对象之前必须已设缓存回调表：编出的值经它交给运行时，没有表时这个
    * 对象没有用处。原因行写出三个回调的状态，便于与"表未设"区分。 */
   if (!p->cache_callbacks_set) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_CACHE_NOT_SET,
         "pfnCreateCompiler: plugin object %p, compiler %p: the cache callback "
         "table is not set (find %p, store %p, set object value keys %p): "
         "pfnSetCallbackDDITable must be called before a compiler object is "
         "created, return E_FAIL (0x80004005)",
         (void *)p, hCompiler.pDrvPrivate,
         (void *)p->cache_callbacks.pfnCompilerCacheFindValue,
         (void *)p->cache_callbacks.pfnCompilerCacheStoreValue,
         (void *)p->cache_callbacks.pfnCompilerCacheSetObjectValueKeys);
      return E_FAIL;
   }

   hr = d3d12_compile_device_create(NULL, &device);
   if (FAILED(hr)) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILER_DEVICE,
         "pfnCreateCompiler: plugin object %p, compiler %p: cannot build the "
         "compile device on the offline transport, hr 0x%08x, return E_FAIL "
         "(0x80004005)",
         (void *)p, hCompiler.pDrvPrivate, (unsigned)hr);
      return E_FAIL;
   }

   c = hCompiler.pDrvPrivate;
   memset(c, 0, sizeof(*c));
   c->magic = D3D12_PLUGIN_COMPILER_MAGIC;
   c->plugin = p;
   c->compile_device = device;
   d3d12_plugin_log("pfnCreateCompiler: plugin object %p, compiler %p: compile "
                    "device %p built on the offline transport (adapter family 0, "
                    "ABI version 0x%016llx, runtime compiler %p)",
                    (void *)p, (void *)c, (void *)device,
                    (unsigned long long)pTarget->ABIVersion,
                    hRTCompiler.handle);
   return S_OK;
}

static VOID APIENTRY
plugin_destroy_compiler(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                        D3D12DDI_HCOMPILER hCompiler)
{
   struct d3d12_plugin *p =
      d3d12_plugin_from_handle(hCompilerDDI, "pfnDestroyCompiler");
   struct d3d12_plugin_compiler *c =
      (struct d3d12_plugin_compiler *)hCompiler.pDrvPrivate;

   if (p == NULL)
      return;
   if (c == NULL || c->magic != D3D12_PLUGIN_COMPILER_MAGIC) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILER_HANDLE,
         "pfnDestroyCompiler: invalid argument: hCompiler %p does not point to a "
         "compiler object (magic 0x%08x, expected 0x%08x), nothing is destroyed",
         (void *)c, c != NULL ? c->magic : 0u, D3D12_PLUGIN_COMPILER_MAGIC);
      return;
   }

   d3d12_plugin_log("pfnDestroyCompiler: compiler %p tearing down its compile "
                    "device %p",
                    (void *)c, (void *)c->compile_device);
   if (c->compile_device != NULL)
      d3d12_compile_device_destroy(c->compile_device);
   c->compile_device = NULL;
   c->plugin = NULL;
   c->magic = 0;
}

/* 按 flags 填查值请求的值类型（pValue 为空，只要长度）。返回项数。 */
static unsigned
plugin_value_probe(unsigned flags, D3D12DDI_COMPILER_CACHE_TYPED_VALUE *values)
{
   unsigned n = 0;

   memset(values, 0, 2 * sizeof(*values));
   if ((flags & D3D12_PLUGIN_VALUE_OBJECT_CODE) != 0) {
      values[n].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE;
      n++;
   }
   if ((flags & D3D12_PLUGIN_VALUE_METADATA) != 0) {
      values[n].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA;
      n++;
   }
   return n;
}

/* 一个阶段的值是否已在会话里：按 flags 要的每份值都问一次长度，全部有值时返回
 * 真。查值回调失败（不是"没有这个键"）写一行原因并按未命中处理，与用户态驱动
 * 把缓存失败当未命中的口径相同。 */
static bool
plugin_stage_value_exists(struct d3d12_plugin *p,
                          D3D12DDI_HRTCOMPILERCACHESESSION session,
                          const D3D12DDI_COMPILER_CACHE_VALUE_KEY *key,
                          unsigned flags)
{
   D3D12DDI_COMPILER_CACHE_TYPED_VALUE values[2];
   unsigned n = plugin_value_probe(flags, values);
   HRESULT hr;

   hr = p->cache_callbacks.pfnCompilerCacheFindValue(session, key, values, n,
                                                     NULL, NULL);
   if (hr == S_OK)
      return true;
   if (hr != DXGI_ERROR_NOT_FOUND) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_QUERY,
         "pfnCompilePipelineState: the find-value callback returned 0x%08x for "
         "%u value type(s), key %u bytes, cache session %p: the value is treated "
         "as not cached and stored again",
         (unsigned)hr, n, (unsigned)D3D12_CACHE_KEY_BYTES, session.handle);
   }
   return false;
}

/* 存一个阶段的值：按 flags 组成目标代码、元数据或两份。元数据是条目头（含这一段
 * 的配对记录）加编译器版本（d3d12_cache_metadata_write_pair），与用户态驱动 0118
 * 版写的同一份格式。 */
static void
plugin_stage_store(struct d3d12_plugin *p,
                   D3D12DDI_HRTCOMPILERCACHESESSION session,
                   const struct d3d12_compile_device_stage *stage,
                   const D3D12DDI_COMPILER_CACHE_VALUE_KEY *key, unsigned flags)
{
   D3D12DDI_COMPILER_CACHE_TYPED_CONST_VALUE values[2];
   unsigned char metadata[D3D12_CACHE_METADATA_BYTES];
   unsigned n = 0;
   HRESULT hr;

   memset(values, 0, sizeof(values));
   memset(metadata, 0, sizeof(metadata));
   if ((flags & D3D12_PLUGIN_VALUE_OBJECT_CODE) != 0) {
      values[n].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_OBJECT_CODE;
      values[n].Value.pValue = stage->object_code;
      values[n].Value.ValueSize = stage->object_code_size;
      n++;
   }
   if ((flags & D3D12_PLUGIN_VALUE_METADATA) != 0) {
      if (d3d12_cache_metadata_write_pair(metadata, sizeof(metadata),
                                          &stage->key, &stage->pair,
                                          stage->compiler_version) !=
          D3D12_CACHE_METADATA_BYTES) {
         d3d12_plugin_log_reason(
            D3D12_PLUGIN_REASON_COMPILE_STORE,
            "pfnCompilePipelineState: cannot write the %u-byte compiler metadata "
            "for key %u bytes (compiler version 0x%016llx), cache session %p: "
            "nothing is stored for this value",
            (unsigned)D3D12_CACHE_METADATA_BYTES, (unsigned)D3D12_CACHE_KEY_BYTES,
            (unsigned long long)stage->compiler_version, session.handle);
         return;
      }
      values[n].Type = D3D12DDI_COMPILER_CACHE_VALUE_TYPE_METADATA;
      values[n].Value.pValue = metadata;
      values[n].Value.ValueSize = D3D12_CACHE_METADATA_BYTES;
      n++;
   }

   hr = p->cache_callbacks.pfnCompilerCacheStoreValue(session, key, values, n);
   if (FAILED(hr)) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_STORE,
         "pfnCompilePipelineState: the store-value callback returned 0x%08x for "
         "%u value(s), key %u bytes (%llu object code bytes), cache session %p: "
         "nothing is stored, the compiled pipeline state is still returned",
         (unsigned)hr, n, (unsigned)D3D12_CACHE_KEY_BYTES,
         (unsigned long long)stage->object_code_size, session.handle);
      return;
   }
   d3d12_plugin_log_verbose(
      "pfnCompilePipelineState: stored %u value(s) for stage 0x%02x, key "
      "%02x%02x%02x%02x..., object code %llu bytes",
      n, stage->stage, stage->key.bytes[0], stage->key.bytes[1],
      stage->key.bytes[2], stage->key.bytes[3],
      (unsigned long long)stage->object_code_size);
}

/* 编过的不能按段存取的管线状态数：第一条写一行原因（五项取值），之后只计数，
 * 详细日志里写出累计数。 */
static volatile LONG plugin_not_cacheable_count;

static void
plugin_note_not_cacheable(const struct d3d12_plugin_compiler *c,
                          D3D12DDI_HRTCOMPILERCACHESESSION session,
                          const struct d3d12_compile_device_stages *stages)
{
   LONG n = InterlockedIncrement(&plugin_not_cacheable_count);

   if (n == 1) {
      d3d12_plugin_log(
         "pfnCompilePipelineState: compiler %p, cache session %p: graphics "
         "pipeline state with geometry=%d tessellation=%d stream_output=%d "
         "view_instancing=%d depth_bounds_empty_pixel=%d: the user-mode driver "
         "neither looks up nor stores the shader cache for such a pipeline "
         "state, so no value is stored for its %u stage(s) and no value key is "
         "reported (later ones are only counted)",
         (const void *)c, session.handle, stages->has_geometry ? 1 : 0,
         stages->has_tessellation ? 1 : 0, stages->has_stream_output ? 1 : 0,
         stages->view_instancing ? 1 : 0,
         stages->depth_bounds_empty_pixel ? 1 : 0, stages->count);
      return;
   }
   d3d12_plugin_log_verbose(
      "pfnCompilePipelineState: compiler %p: pipeline state %ld that cannot be "
      "stored per stage (geometry=%d tessellation=%d stream_output=%d "
      "view_instancing=%d depth_bounds_empty_pixel=%d), nothing is stored",
      (const void *)c, (long)n, stages->has_geometry ? 1 : 0,
      stages->has_tessellation ? 1 : 0, stages->has_stream_output ? 1 : 0,
      stages->view_instancing ? 1 : 0, stages->depth_bounds_empty_pixel ? 1 : 0);
}

static HRESULT APIENTRY
plugin_compile_pipeline_state(
   D3D12DDI_HCOMPILER hCompiler,
   D3D12DDI_HRTCOMPILERCACHESESSION hrtCompilerCacheSession,
   D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAGS ValueTypeFlags,
   const D3D12DDIARG_COMPILER_COMPILE_PIPELINE_STATE *pPipelineStateArg)
{
   struct d3d12_plugin_compiler *c =
      plugin_compiler_from_handle(hCompiler, "pfnCompilePipelineState");
   struct d3d12_compile_device_stages stages;
   D3D12DDI_COMPILER_CACHE_VALUE_KEY keys[D3D12_COMPILE_DEVICE_MAX_STAGES];
   unsigned flags = (unsigned)ValueTypeFlags;
   unsigned stored_flags;
   unsigned key_count;
   unsigned extra;
   HRESULT hr;
   unsigned i;

   if (c == NULL)
      return E_INVALIDARG;
   if (hrtCompilerCacheSession.handle == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_SESSION,
         "pfnCompilePipelineState: invalid argument: compiler %p, value type "
         "flags 0x%x, pipeline state arguments %p, but the cache session handle "
         "is NULL, return E_INVALIDARG (0x80070057): there is no cache session to "
         "store the values in",
         (void *)c, flags, (const void *)pPipelineStateArg);
      return E_INVALIDARG;
   }
   extra = flags & ~D3D12_PLUGIN_VALUE_STORED;
   if (extra != 0) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_FLAGS,
         "pfnCompilePipelineState: compiler %p, cache session %p: value type "
         "flags 0x%x carry bits 0x%x outside object code (0x1) and metadata "
         "(0x2); those bits are ignored because this driver produces neither "
         "debug PDB (0x4) nor performance data (0x8)",
         (void *)c, hrtCompilerCacheSession.handle, flags, extra);
   }
   stored_flags = flags & D3D12_PLUGIN_VALUE_STORED;
   if (pPipelineStateArg == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_ARGS,
         "pfnCompilePipelineState: invalid argument: compiler %p, cache session "
         "%p, value type flags 0x%x, pPipelineStateArg is NULL, return "
         "E_INVALIDARG (0x80070057)",
         (void *)c, hrtCompilerCacheSession.handle, flags);
      return E_INVALIDARG;
   }

   hr = d3d12_compile_device_compile(c->compile_device, pPipelineStateArg,
                                     &stages);
   if (FAILED(hr)) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_FAILED,
         "pfnCompilePipelineState: compiler %p, cache session %p, value type "
         "flags 0x%x: the pipeline state was not built, hr 0x%08x; nothing is "
         "stored and nothing is reported to the session",
         (void *)c, hrtCompilerCacheSession.handle, flags, (unsigned)hr);
      return hr;
   }
   if (stages.count == 0 || stages.count > D3D12_COMPILE_DEVICE_MAX_STAGES) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_FAILED,
         "pfnCompilePipelineState: compiler %p: the compile device reported %u "
         "stage(s) for one pipeline state (the limit is %u), return E_FAIL "
         "(0x80004005)",
         (void *)c, stages.count, (unsigned)D3D12_COMPILE_DEVICE_MAX_STAGES);
      d3d12_compile_device_stages_finish(&stages);
      return E_FAIL;
   }

   /* 每阶段按键查一次，已有值时不再存；没有时按 flags 存。键按阶段号升序交给
    * SetObjectValueKeys（编译设备按这个次序给出）。不能按段存取的管线状态不查、
    * 不存，交 0 个键。 */
   key_count = stages.stages_cacheable ? stages.count : 0u;
   if (!stages.stages_cacheable)
      plugin_note_not_cacheable(c, hrtCompilerCacheSession, &stages);
   for (i = 0; i < key_count; i++) {
      const struct d3d12_compile_device_stage *stage = &stages.stage[i];
      D3D12DDI_COMPILER_CACHE_VALUE_KEY key;
      bool exists;

      memset(&key, 0, sizeof(key));
      key.pKey = stage->key.bytes;
      key.KeySize = D3D12_CACHE_KEY_BYTES;
      keys[i] = key;

      if (stored_flags == 0)
         continue;
      exists = plugin_stage_value_exists(c->plugin, hrtCompilerCacheSession, &key,
                                         stored_flags);
      if (exists) {
         d3d12_plugin_log_verbose(
            "pfnCompilePipelineState: stage 0x%02x already has the requested "
            "value(s) in the cache session, nothing is stored",
            stage->stage);
         continue;
      }
      plugin_stage_store(c->plugin, hrtCompilerCacheSession, stage, &key,
                         stored_flags);
   }

   hr = c->plugin->cache_callbacks.pfnCompilerCacheSetObjectValueKeys(
      hrtCompilerCacheSession, keys, key_count);
   if (FAILED(hr)) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_COMPILE_KEYS,
         "pfnCompilePipelineState: the set-object-value-keys callback returned "
         "0x%08x for %u key(s), cache session %p: the pipeline state and its "
         "values are still returned",
         (unsigned)hr, key_count, hrtCompilerCacheSession.handle);
   } else {
      d3d12_plugin_log("pfnCompilePipelineState: compiler %p: %s pipeline state "
                       "compiled on the offline transport, %u stage(s), value "
                       "type flags 0x%x (stored bits 0x%x), %u key(s) reported to "
                       "the cache session %p",
                       (void *)c,
                       stages.count > 1 || stages.stage[0].stage !=
                                              D3D12_CACHE_STAGE_NONE
                          ? "graphics"
                          : "compute",
                       stages.count, flags, stored_flags, key_count,
                       hrtCompilerCacheSession.handle);
   }

   d3d12_compile_device_stages_finish(&stages);
   return S_OK;
}

/* ---- 状态对象的五项 --------------------------------------------------------
 *
 * 本驱动没有光线追踪与工作图，状态对象一律不建：两个求大小返回 0、两个编译回
 * E_NOTIMPL、销毁空操作，各写一行原因（对象、参数与状态对象句柄）。 */

static void
plugin_compiler_state_object_reject(enum d3d12_plugin_reason id, const char *entry,
                                    D3D12DDI_HCOMPILER hCompiler,
                                    const void *pArgs)
{
   d3d12_plugin_log_reason(
      id,
      "%s: compiler %p, arguments %p: this plugin does not compile state objects "
      "(the driver has no raytracing or work graph support), the state object is "
      "not built",
      entry, (void *)hCompiler.pDrvPrivate, pArgs);
}

static SIZE_T APIENTRY
plugin_calc_private_state_object_size(
   D3D12DDI_HCOMPILER hCompiler,
   const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *pCreateStateObject)
{
   plugin_compiler_state_object_reject(D3D12_PLUGIN_REASON_STATE_OBJECT_SIZE,
                                       "pfnCalcPrivateStateObjectSize", hCompiler,
                                       pCreateStateObject);
   return 0;
}

static HRESULT APIENTRY
plugin_compile_create_state_object(
   D3D12DDI_HCOMPILER hCompiler,
   D3D12DDI_HRTCOMPILERCACHESESSION hrtCompilerCacheSession,
   D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAGS ValueTypeFlags,
   const D3D12DDIARG_CREATE_STATE_OBJECT_0054 *pCreateStateObject,
   D3D12DDI_HCOMPILERSTATEOBJECT hStateObject)
{
   d3d12_plugin_log_reason(
      D3D12_PLUGIN_REASON_STATE_OBJECT_CREATE,
      "pfnCompileCreateStateObject: compiler %p, cache session %p, value type "
      "flags 0x%x, arguments %p, state object %p: this plugin does not compile "
      "state objects, return E_NOTIMPL (0x80004001)",
      hCompiler.pDrvPrivate, hrtCompilerCacheSession.handle,
      (unsigned)ValueTypeFlags, (const void *)pCreateStateObject,
      hStateObject.pDrvPrivate);
   return E_NOTIMPL;
}

static SIZE_T APIENTRY
plugin_calc_private_add_to_state_object_size(
   D3D12DDI_HCOMPILER hCompiler,
   const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 *pAddToStateObject)
{
   plugin_compiler_state_object_reject(
      D3D12_PLUGIN_REASON_STATE_OBJECT_ADD_SIZE,
      "pfnCalcPrivateAddToStateObjectSize", hCompiler, pAddToStateObject);
   return 0;
}

static HRESULT APIENTRY
plugin_compile_add_to_state_object(
   D3D12DDI_HCOMPILER hCompiler,
   D3D12DDI_HRTCOMPILERCACHESESSION hrtCompilerCacheSession,
   D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAGS ValueTypeFlags,
   const D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 *pAddToStateObject,
   D3D12DDI_HCOMPILERSTATEOBJECT hStateObject)
{
   d3d12_plugin_log_reason(
      D3D12_PLUGIN_REASON_STATE_OBJECT_ADD,
      "pfnCompileAddToStateObject: compiler %p, cache session %p, value type "
      "flags 0x%x, arguments %p, state object %p: this plugin does not compile "
      "state objects, return E_NOTIMPL (0x80004001)",
      hCompiler.pDrvPrivate, hrtCompilerCacheSession.handle,
      (unsigned)ValueTypeFlags, (const void *)pAddToStateObject,
      hStateObject.pDrvPrivate);
   return E_NOTIMPL;
}

static VOID APIENTRY
plugin_destroy_state_object(D3D12DDI_HCOMPILER hCompiler,
                            D3D12DDI_HCOMPILERSTATEOBJECT hStateObject)
{
   d3d12_plugin_log_verbose("pfnDestroyStateObject: compiler %p, state object %p: "
                            "nothing to destroy (state objects are not created)",
                            hCompiler.pDrvPrivate, hStateObject.pDrvPrivate);
}

void
d3d12_plugin_compiler_install(D3D12DDI_COMPILER_FUNCS *table)
{
   if (table == NULL)
      return;
   table->pfnCalcPrivateCompilerSize = plugin_calc_private_compiler_size;
   table->pfnCreateCompiler = plugin_create_compiler;
   table->pfnDestroyCompiler = plugin_destroy_compiler;
   table->pfnCompilePipelineState = plugin_compile_pipeline_state;
   table->pfnCalcPrivateStateObjectSize = plugin_calc_private_state_object_size;
   table->pfnCompileCreateStateObject = plugin_compile_create_state_object;
   table->pfnCalcPrivateAddToStateObjectSize =
      plugin_calc_private_add_to_state_object_size;
   table->pfnCompileAddToStateObject = plugin_compile_add_to_state_object;
   table->pfnDestroyStateObject = plugin_destroy_state_object;
}
