/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 假的状态对象编译运行时（接口与口径见 d3d12_fake_compiler_rt.h）。缓存会话的
 * 三个回调按正式头 d3d12compilerddi.h 的原型写，语义照 SDK 头
 * um/d3d12umddi.h 的 ID3D12CompilerCacheSession::FindValue 与 StoreValue：
 *   - 查值：请求的每个值类型都在才算命中，缺一个回 DXGI_ERROR_NOT_FOUND；
 *     命中时按 ValueSize 与 pCallbackFunc 的两种取法填值，缓冲不够回
 *     DXGI_ERROR_MORE_DATA 并写出实际大小。
 *   - 存值：同键同类型的旧值换掉，其余追加。
 *   - 设对象键：记下最近一次交来的全部键（按交来的次序）。
 */
// 文档：D12-CACH-PLUG

#include "d3d12_fake_compiler_rt.h"

#include <stdlib.h>
#include <string.h>

/* 会话句柄（D3D12DDI_HRTCOMPILERCACHESESSION）的 handle 指向本结构。 */
static struct d3d12_fake_compiler_cache_value *
fake_value_find(struct d3d12_fake_compiler_rt *rt,
                const D3D12DDI_COMPILER_CACHE_VALUE_KEY *pKey,
                D3D12DDI_COMPILER_CACHE_VALUE_TYPE type)
{
   struct d3d12_fake_compiler_cache_value *v;

   for (v = rt->values; v != NULL; v = v->next) {
      if (v->type == type && v->key_size == pKey->KeySize &&
          memcmp(v->key, pKey->pKey, pKey->KeySize) == 0)
         return v;
   }
   return NULL;
}

static HRESULT
fake_value_set(struct d3d12_fake_compiler_rt *rt,
               const D3D12DDI_COMPILER_CACHE_VALUE_KEY *pKey,
               D3D12DDI_COMPILER_CACHE_VALUE_TYPE type, const void *value,
               SIZE_T value_size)
{
   struct d3d12_fake_compiler_cache_value *v = fake_value_find(rt, pKey, type);

   if (v == NULL) {
      v = calloc(1, sizeof(*v));
      if (v == NULL)
         return E_OUTOFMEMORY;
      v->key = malloc(pKey->KeySize);
      if (v->key == NULL) {
         free(v);
         return E_OUTOFMEMORY;
      }
      memcpy(v->key, pKey->pKey, pKey->KeySize);
      v->key_size = pKey->KeySize;
      v->type = type;
      v->next = rt->values;
      rt->values = v;
   }
   free(v->value);
   v->value = NULL;
   v->value_size = 0;
   if (value_size != 0) {
      v->value = malloc(value_size);
      if (v->value == NULL)
         return E_OUTOFMEMORY;
      memcpy(v->value, value, value_size);
      v->value_size = value_size;
   }
   return S_OK;
}

static HRESULT APIENTRY
fake_find_value(D3D12DDI_HRTCOMPILERCACHESESSION hrtCompilerCache,
                const D3D12DDI_COMPILER_CACHE_VALUE_KEY *pValueKey,
                D3D12DDI_COMPILER_CACHE_TYPED_VALUE *pValues, UINT NumValues,
                PFND3D12DDI_COMPILER_ALLOCATION pCallbackFunc, void *pContext)
{
   struct d3d12_fake_compiler_rt *rt =
      (struct d3d12_fake_compiler_rt *)hrtCompilerCache.handle;
   unsigned i;

   if (rt == NULL || pValueKey == NULL || pValueKey->pKey == NULL ||
       (pValues == NULL && NumValues != 0))
      return E_INVALIDARG;
   rt->find_calls++;
   /* 请求的每个类型都要有，缺一个按未命中回答（先查一遍，不写输出）。 */
   for (i = 0; i < NumValues; i++) {
      if (fake_value_find(rt, pValueKey, pValues[i].Type) == NULL) {
         rt->find_misses++;
         return DXGI_ERROR_NOT_FOUND;
      }
   }
   for (i = 0; i < NumValues; i++) {
      struct d3d12_fake_compiler_cache_value *v =
         fake_value_find(rt, pValueKey, pValues[i].Type);

      if (pValues[i].Value.pValue == NULL) {
         pValues[i].Value.ValueSize = v->value_size;
         continue;
      }
      if (pValues[i].Value.ValueSize != 0) {
         if (pValues[i].Value.ValueSize < v->value_size) {
            pValues[i].Value.ValueSize = v->value_size;
            return DXGI_ERROR_MORE_DATA;
         }
         memcpy(pValues[i].Value.pValue, v->value, v->value_size);
         pValues[i].Value.ValueSize = v->value_size;
         continue;
      }
      if (pCallbackFunc != NULL) {
         void *buffer = pCallbackFunc(v->value_size, pContext);

         if (buffer == NULL)
            return E_OUTOFMEMORY;
         memcpy(buffer, v->value, v->value_size);
         pValues[i].Value.pValue = buffer;
         pValues[i].Value.ValueSize = v->value_size;
         continue;
      }
      pValues[i].Value.ValueSize = v->value_size;
   }
   return S_OK;
}

static HRESULT APIENTRY
fake_store_value(D3D12DDI_HRTCOMPILERCACHESESSION hrtCompilerCacheSession,
                 const D3D12DDI_COMPILER_CACHE_VALUE_KEY *pValueKey,
                 const D3D12DDI_COMPILER_CACHE_TYPED_CONST_VALUE *pValues,
                 UINT NumValues)
{
   struct d3d12_fake_compiler_rt *rt =
      (struct d3d12_fake_compiler_rt *)hrtCompilerCacheSession.handle;
   unsigned i;

   if (rt == NULL || pValueKey == NULL || pValueKey->pKey == NULL ||
       (pValues == NULL && NumValues != 0))
      return E_INVALIDARG;
   rt->store_calls++;
   for (i = 0; i < NumValues; i++) {
      HRESULT hr = fake_value_set(rt, pValueKey, pValues[i].Type,
                                  pValues[i].Value.pValue,
                                  pValues[i].Value.ValueSize);

      if (FAILED(hr))
         return hr;
      rt->stored_values++;
   }
   return S_OK;
}

static HRESULT APIENTRY
fake_set_object_value_keys(
   D3D12DDI_HRTCOMPILERCACHESESSION hrtCompilerCacheSession,
   const D3D12DDI_COMPILER_CACHE_VALUE_KEY *pValueKeys, UINT NumValueKeys)
{
   struct d3d12_fake_compiler_rt *rt =
      (struct d3d12_fake_compiler_rt *)hrtCompilerCacheSession.handle;
   struct d3d12_fake_compiler_cache_key **tail = &rt->object_keys;
   unsigned i;

   if (rt == NULL || (pValueKeys == NULL && NumValueKeys != 0))
      return E_INVALIDARG;
   rt->set_keys_calls++;
   rt->set_keys_total += NumValueKeys;
   /* 先放掉上一次的键，再按交来的次序追加。 */
   while (rt->object_keys != NULL) {
      struct d3d12_fake_compiler_cache_key *k = rt->object_keys;

      rt->object_keys = k->next;
      free(k->key);
      free(k);
   }
   for (i = 0; i < NumValueKeys; i++) {
      struct d3d12_fake_compiler_cache_key *k = calloc(1, sizeof(*k));

      if (k == NULL)
         return E_OUTOFMEMORY;
      k->key = malloc(pValueKeys[i].KeySize != 0 ? pValueKeys[i].KeySize : 1);
      if (k->key == NULL) {
         free(k);
         return E_OUTOFMEMORY;
      }
      if (pValueKeys[i].KeySize != 0)
         memcpy(k->key, pValueKeys[i].pKey, pValueKeys[i].KeySize);
      k->key_size = pValueKeys[i].KeySize;
      *tail = k;
      tail = &k->next;
   }
   return S_OK;
}

void
d3d12_fake_compiler_rt_reset_cache(struct d3d12_fake_compiler_rt *rt)
{
   struct d3d12_fake_compiler_cache_value *v;
   struct d3d12_fake_compiler_cache_key *k;

   if (rt == NULL)
      return;
   while ((v = rt->values) != NULL) {
      rt->values = v->next;
      free(v->key);
      free(v->value);
      free(v);
   }
   while ((k = rt->object_keys) != NULL) {
      rt->object_keys = k->next;
      free(k->key);
      free(k);
   }
   rt->find_calls = 0;
   rt->find_misses = 0;
   rt->store_calls = 0;
   rt->stored_values = 0;
   rt->set_keys_calls = 0;
   rt->set_keys_total = 0;
}

HRESULT
d3d12_fake_compiler_rt_open(struct d3d12_fake_compiler_rt *rt,
                            PFND3D12DDI_COMPILER_OPEN_DDI open,
                            UINT64 usermode_ddi_version)
{
   D3D12DDIARG_COMPILER_OPEN_DDI args;
   UINT64 versions[8];
   UINT32 count = 0;
   HRESULT hr;

   if (rt == NULL || open == NULL)
      return E_INVALIDARG;
   memset(rt, 0, sizeof(*rt));
   memset(&args, 0, sizeof(args));
   args.hRTCompilerDDI.handle = rt;
   args.pDDIFuncs = &rt->funcs;

   hr = open(&args);
   if (FAILED(hr))
      return hr;
   rt->hCompilerDDI = args.hCompilerDDI;

   /* 两步问版本：先个数，再数组（接口见 d3d12compilerddi.h 的
    * pfnGetSupportedVersions）。选第一个版本，与运行时挑"两边都
    * 支持的最新版本"的缺省做法相同（这里只有一个）。 */
   hr = rt->funcs.pfnGetSupportedVersions(rt->hCompilerDDI, &count, NULL);
   if (FAILED(hr) || count == 0 || count > 8)
      return FAILED(hr) ? hr : E_FAIL;
   count = 8;
   hr = rt->funcs.pfnGetSupportedVersions(rt->hCompilerDDI, &count, versions);
   if (FAILED(hr) || count == 0)
      return FAILED(hr) ? hr : E_FAIL;
   rt->plugin_version = versions[0];
   rt->usermode_version = usermode_ddi_version;
   hr = rt->funcs.pfnSetSelectedVersion(rt->hCompilerDDI, rt->plugin_version,
                                        rt->usermode_version);
   if (FAILED(hr))
      return hr;

   hr = rt->funcs.pfnFillDDITable(rt->hCompilerDDI,
                                  D3D12DDI_COMPILER_TABLE_TYPE_CAPABILITIES,
                                  &rt->caps, sizeof(rt->caps));
   if (FAILED(hr))
      return hr;
   hr = rt->funcs.pfnFillDDITable(rt->hCompilerDDI,
                                  D3D12DDI_COMPILER_TABLE_TYPE_COMPILER,
                                  &rt->compiler, sizeof(rt->compiler));
   if (FAILED(hr))
      return hr;

   rt->callbacks.pfnCompilerCacheFindValue = fake_find_value;
   rt->callbacks.pfnCompilerCacheStoreValue = fake_store_value;
   rt->callbacks.pfnCompilerCacheSetObjectValueKeys =
      fake_set_object_value_keys;
   hr = rt->funcs.pfnSetCallbackDDITable(
      rt->hCompilerDDI, D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE_CACHE,
      &rt->callbacks, sizeof(rt->callbacks));
   return hr;
}

void
d3d12_fake_compiler_rt_close(struct d3d12_fake_compiler_rt *rt)
{
   if (rt == NULL)
      return;
   if (rt->hCompilerDDI.pDrvPrivate != NULL) {
      rt->funcs.pfnDestroyCompilerDDI(rt->hCompilerDDI);
      memset(&rt->hCompilerDDI, 0, sizeof(rt->hCompilerDDI));
   }
   d3d12_fake_compiler_rt_reset_cache(rt);
}
