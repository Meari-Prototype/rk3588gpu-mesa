/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器缓存的查与存（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）。
 *
 * 缓存值 = d3d12_cache_rules.h 的条目头（魔数 D2K1、格式版本、键长、键的完整
 * 副本与配对记录，1904 字节）+ PanVK 着色器的序列化字节。查的两步与失败处理照 D3D11 前端
 * （src/gallium/frontends/d3d10umd/d3d11/ShaderCache.cpp 的 PanfrostCacheGet）：先传
 * 空指针问长度，再传缓冲取值。运行时对没有的键返回 DXGI_ERROR_NOT_FOUND
 * （0x887A0002），这是普通的未命中：计进 misses，不写原因行；其余失败码、两次
 * 之间长度变了、头校验不过、多余长度越界、反序列化失败，都按未命中处理、计进
 * 查失败，不向应用报错。存缓存分成两段：准备阶段在管线创建线程完成序列化、加
 * 条目头与算哈希，得到自包含的存入项（不引用着色器对象与管线状态）；提交阶段经
 * d3d12_bgp_submit 交由运行时的后台线程调用 pfnShaderCacheStoreValueCb 并计数，
 * 未能排队时退回当前调用线程即时执行。回调返回 DXGI_ERROR_ALREADY_EXISTS
 * （开发板实测 0x887A0036）表示该键已有条目，按条目已存在计入 stores，不写原因
 * 行；其余失败计入 store_failures 并写原因行，同样不向应用报错。
 *
 * 启用 0118 版（3）时一个键存两份值（目标代码与编译器元数据），取值回调一次问
 * 两个长度、再一次取两份值，未用回调在值取回却没用上时调用；0021 版（1）的单个
 * 值路径与接入 0118 之前逐字节相同。两份值的格式与命中判定见
 * d3d12_shader_cache_lookup_0118 的注释。
 *
 * 代价：
 *   1. 同一进程在已排队存入尚未执行时再次创建同一管线，查询会未命中并重新编译
 *      （与普通缓存未命中相同，不影响功能正确性）。
 *   2. 进程在存入执行前销毁设备时，运行时可能取消该后台工作项，导致下次运行
 *      缓存未命中。设置环境变量 RK_D3D12_BGP=0 可退回调用线程同步存入，用于
 *      排障与开发板对照。
 *
 * 线程与锁：模块内的计数表 d3d12_shader_cache_states 由 SRWLOCK 保护，所有
 * 计数字段通过 util/u_atomic.h 原子操作维护。仅在查找、建项、原子计数与快照
 * 清零时短暂持有该锁，绝不在持锁期间调用任何运行时回调、日志写入或
 * d3d12_bgp_submit。
 *
 * 为什么失败要"每种写一行"：上板时一轮日志就能看出是谁拒绝了——缓存键、值的
 * 长度、头的哪一项、反序列化的返回码以及存值在后台线程还是调用线程执行都写在
 * 行里，同一原因之后只计数（d3d12_log_once）。普通的未命中（运行时的缓存里
 * 没有这个键，或运行时返回 DXGI_ERROR_NOT_FOUND）不是失败，不写原因行，避免首次
 * 运行写满日志。
 *
 * 详细档下每次查询与每次存入各写一行整份键的摘要（d3d12_shader_cache_log_key）：
 * 管线日志里的阶段键只写出键的前 8 字节，同一份着色器配不同根签名时两行看起来
 * 相同，查与存两侧是否同一个键要靠这一行比对。
 *
 * 长度一律按 64 位算：运行时会话交来的长度是 SIZE_T，值来自进程外（另一台机器、
 * 旧驱动），先判上限再分配，头校验之前先核数据本身放不下每一段。上限取 16 MiB，
 * 远超一个着色器的序列化字节（本驱动的 Mali 二进制在几 KB 量级），只用来挡住
 * 损坏或回绕的长度。
 *
 * 前端不包含 Vulkan 头，也不点名调 PanVK 一侧的入口：序列化与读回经后端表的
 * shader_serialize 与 shader_deserialize 两项（d3d12_shader_backend.h，返回 HRESULT）。
 * 表项为空（不带 PanVK 的档）时查与存各走"没有 PanVK 一侧"的失败行。
 *
 * 文档：D12-CACH-SHC
 */

#include "d3d12_shader_cache.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_background.h"
#include "d3d12_asd.h"
#include "d3d12_device.h"
#include "d3d12_shader_backend.h"
#include "d3d12_log.h"

#include "util/blob.h"
#include "util/u_atomic.h"

/* 序列化与读回经后端表的两项（d3d12_shader_backend.h 的 shader_serialize 与
 * shader_deserialize，PanVK 一侧的实现在 d3d12_shader_panvk.c）。失败时 PanVK
 * 一侧不打印，原因由本文件按对象与字段写；返回码按 HRESULT 写进原因行。
 *
 * 没有编 Vulkan 驱动时（-Dvulkan-drivers 不含 panfrost）后端表不装这两项：查与存
 * 各走"没有 PanVK 一侧"的失败行。本文件不引 PanVK 的符号，DLL 在不带 Vulkan 驱动
 * 的档也能链接。 */

/* 缓存值的长度上限：条目头加上 16 MiB 的序列化字节。超过按未命中处理并写一行
 * 原因（数据来自进程外，长度可以是任意的 64 位数）。 */
#define D3D12_SHADER_CACHE_MAX_PAYLOAD_BYTES (16u * 1024u * 1024u)
#define D3D12_SHADER_CACHE_MAX_VALUE_BYTES                                  \
   (D3D12_CACHE_HEADER_BYTES + D3D12_SHADER_CACHE_MAX_PAYLOAD_BYTES)

/* 同时记着计数的设备数上限。D3D12 应用通常只建一两台设备；表满时最早的一台被
 * 顶掉，顶掉之前先写它的汇总行（那时它多半已经销毁）。 */
#define D3D12_SHADER_CACHE_MAX_DEVICES 8u

enum d3d12_shader_cache_count_kind {
   D3D12_SHADER_CACHE_COUNT_LOOKUPS = 0,
   D3D12_SHADER_CACHE_COUNT_HITS,
   D3D12_SHADER_CACHE_COUNT_MISSES,
   D3D12_SHADER_CACHE_COUNT_STORES,
   D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES,
   D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
   D3D12_SHADER_CACHE_COUNT_DISABLED,
   D3D12_SHADER_CACHE_COUNT_DEFERRED_STORES,
   D3D12_SHADER_CACHE_COUNT_PAIR_MISMATCHES,
};

struct d3d12_shader_cache_state {
   struct d3d12_device *device;
   struct d3d12_shader_cache_counts counts;
};

/* 自包含的存入工作负载：包含预置哈希、完整 1884 字节键、值的缓冲及总字节数，
 * 不引用任何着色器或管线状态对象。0118 版存两份值：value/total 是目标代码，
 * metadata/metadata_total 是条目头加编译器版本；0021 版只存 value/total，
 * metadata 为空。 */
struct d3d12_shader_cache_store_item {
   D3D12DDI_SHADERCACHE_HASH hash;
   struct d3d12_cache_key key;
   /* 0118 版交给存值回调的运行时管线状态句柄：建管线状态的入口交下来，排队到
    * 后台时随本项复制。0021 版不用。 */
   D3D12DDI_HRTPIPELINESTATE hRTPipelineState;
   unsigned char *value;
   size_t total;
   unsigned char *metadata;
   size_t metadata_total;
};

/* 模块内的计数表及其保护锁。仅在访问表槽位时短暂持有，绝不在持锁状态下调用
 * 回调或日志函数。 */
static SRWLOCK d3d12_shader_cache_lock = SRWLOCK_INIT;
static struct d3d12_shader_cache_state
   d3d12_shader_cache_states[D3D12_SHADER_CACHE_MAX_DEVICES];
static int32_t d3d12_shader_cache_live_allocs;

static uint64_t *
d3d12_shader_cache_count_ptr(struct d3d12_shader_cache_counts *c,
                             enum d3d12_shader_cache_count_kind kind)
{
   switch (kind) {
   case D3D12_SHADER_CACHE_COUNT_LOOKUPS:
      return &c->lookups;
   case D3D12_SHADER_CACHE_COUNT_HITS:
      return &c->hits;
   case D3D12_SHADER_CACHE_COUNT_MISSES:
      return &c->misses;
   case D3D12_SHADER_CACHE_COUNT_STORES:
      return &c->stores;
   case D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES:
      return &c->lookup_failures;
   case D3D12_SHADER_CACHE_COUNT_STORE_FAILURES:
      return &c->store_failures;
   case D3D12_SHADER_CACHE_COUNT_DISABLED:
      return &c->disabled;
   case D3D12_SHADER_CACHE_COUNT_DEFERRED_STORES:
      return &c->deferred_stores;
   case D3D12_SHADER_CACHE_COUNT_PAIR_MISMATCHES:
      return &c->pair_mismatches;
   default:
      return NULL;
   }
}

static void
d3d12_shader_cache_read_counts_locked(struct d3d12_shader_cache_state *state,
                                      struct d3d12_shader_cache_counts *out)
{
   out->lookups = p_atomic_read(&state->counts.lookups);
   out->hits = p_atomic_read(&state->counts.hits);
   out->misses = p_atomic_read(&state->counts.misses);
   out->stores = p_atomic_read(&state->counts.stores);
   out->lookup_failures = p_atomic_read(&state->counts.lookup_failures);
   out->store_failures = p_atomic_read(&state->counts.store_failures);
   out->disabled = p_atomic_read(&state->counts.disabled);
   out->deferred_stores = p_atomic_read(&state->counts.deferred_stores);
   out->pair_mismatches = p_atomic_read(&state->counts.pair_mismatches);
}

static void
d3d12_shader_cache_clear_state_locked(struct d3d12_shader_cache_state *state)
{
   state->device = NULL;
   p_atomic_set(&state->counts.lookups, 0);
   p_atomic_set(&state->counts.hits, 0);
   p_atomic_set(&state->counts.misses, 0);
   p_atomic_set(&state->counts.stores, 0);
   p_atomic_set(&state->counts.lookup_failures, 0);
   p_atomic_set(&state->counts.store_failures, 0);
   p_atomic_set(&state->counts.disabled, 0);
   p_atomic_set(&state->counts.deferred_stores, 0);
   p_atomic_set(&state->counts.pair_mismatches, 0);
}

/* 在锁外写出某台设备的缓存汇总行。没有缓存活动时不写。 */
static void
d3d12_shader_cache_report_snapshot(struct d3d12_device *dev,
                                   const struct d3d12_shader_cache_counts *c)
{
   const bool active = c->lookups != 0 || c->stores != 0 ||
                       c->deferred_stores != 0 || c->lookup_failures != 0 ||
                       c->store_failures != 0;

   if (dev != NULL && active) {
      d3d12_log("shader cache summary: device %p lookups=%llu hits=%llu "
                "misses=%llu stores=%llu lookup failures=%llu store "
                "failures=%llu disabled=%llu deferred stores=%llu pair "
                "mismatches=%llu",
                (void *)dev, (unsigned long long)c->lookups,
                (unsigned long long)c->hits, (unsigned long long)c->misses,
                (unsigned long long)c->stores,
                (unsigned long long)c->lookup_failures,
                (unsigned long long)c->store_failures,
                (unsigned long long)c->disabled,
                (unsigned long long)c->deferred_stores,
                (unsigned long long)c->pair_mismatches);
   }
}

static struct d3d12_shader_cache_state *
d3d12_shader_cache_find_locked(struct d3d12_device *dev)
{
   unsigned i;

   for (i = 0; i < D3D12_SHADER_CACHE_MAX_DEVICES; i++) {
      if (d3d12_shader_cache_states[i].device == dev)
         return &d3d12_shader_cache_states[i];
   }
   return NULL;
}

/* 查找或分配一台设备的计数表项（须持 d3d12_shader_cache_lock）。表满时先
 * 读出并清空第 0 项，由调用方在放锁后写出被顶掉设备的汇总行。 */
static struct d3d12_shader_cache_state *
d3d12_shader_cache_acquire_locked(
   struct d3d12_device *dev, bool create, struct d3d12_device **evicted_dev,
   struct d3d12_shader_cache_counts *evicted_counts)
{
   struct d3d12_shader_cache_state *state;
   unsigned i;

   *evicted_dev = NULL;
   state = d3d12_shader_cache_find_locked(dev);
   if (state != NULL || !create)
      return state;

   for (i = 0; i < D3D12_SHADER_CACHE_MAX_DEVICES; i++) {
      if (d3d12_shader_cache_states[i].device == NULL) {
         d3d12_shader_cache_clear_state_locked(&d3d12_shader_cache_states[i]);
         d3d12_shader_cache_states[i].device = dev;
         return &d3d12_shader_cache_states[i];
      }
   }

   *evicted_dev = d3d12_shader_cache_states[0].device;
   d3d12_shader_cache_read_counts_locked(&d3d12_shader_cache_states[0],
                                         evicted_counts);
   d3d12_shader_cache_clear_state_locked(&d3d12_shader_cache_states[0]);
   d3d12_shader_cache_states[0].device = dev;
   return &d3d12_shader_cache_states[0];
}

/* 确保设备在计数表中有槽位，供后台排队前登记。 */
static void
d3d12_shader_cache_touch_state(struct d3d12_device *dev)
{
   struct d3d12_device *evicted_dev = NULL;
   struct d3d12_shader_cache_counts evicted_counts;

   if (dev == NULL)
      return;
   memset(&evicted_counts, 0, sizeof(evicted_counts));
   AcquireSRWLockExclusive(&d3d12_shader_cache_lock);
   d3d12_shader_cache_acquire_locked(dev, true, &evicted_dev, &evicted_counts);
   ReleaseSRWLockExclusive(&d3d12_shader_cache_lock);
   if (evicted_dev != NULL)
      d3d12_shader_cache_report_snapshot(evicted_dev, &evicted_counts);
}

/* 原子递增指定设备的某项计数。create 为真时若设备尚未建槽则自动分配。 */
static void
d3d12_shader_cache_count_inc(struct d3d12_device *dev,
                             enum d3d12_shader_cache_count_kind kind,
                             bool create)
{
   struct d3d12_device *evicted_dev = NULL;
   struct d3d12_shader_cache_counts evicted_counts;
   struct d3d12_shader_cache_state *state;
   uint64_t *field;

   if (dev == NULL)
      return;
   memset(&evicted_counts, 0, sizeof(evicted_counts));
   AcquireSRWLockExclusive(&d3d12_shader_cache_lock);
   state = d3d12_shader_cache_acquire_locked(dev, create, &evicted_dev,
                                             &evicted_counts);
   if (state != NULL) {
      field = d3d12_shader_cache_count_ptr(&state->counts, kind);
      if (field != NULL)
         p_atomic_inc(field);
   }
   ReleaseSRWLockExclusive(&d3d12_shader_cache_lock);
   if (evicted_dev != NULL)
      d3d12_shader_cache_report_snapshot(evicted_dev, &evicted_counts);
}

/* 0118 版的原因行：调用点统一记成 "shader cache 0118"，键取下面的原因串，与
 * 0021 路径的原因行分开计数。 */
#define D3D12_SHADER_CACHE_LOG_0118(key, ...)                                  \
   d3d12_log_once("shader cache 0118", (key), __VA_ARGS__)

/* 详细档下记一行整份键的摘要（定义在下面，0118 的查缓存也要用）。 */
static void
d3d12_shader_cache_log_key(const char *where, const struct d3d12_cache_key *key);

/* 启用的着色器缓存特性版本：0 = 未启用，1 = 0021 版（单个值），3 = 0118 版（两份
 * 值）。版本由扩展特性表的 pfnEnableExtendedFeature 记进设备对象。 */
static UINT32
d3d12_shader_cache_version(const struct d3d12_device *dev)
{
   return dev->ext_feature_version[(unsigned)D3D12DDI_FEATURE_0021_SHADERCACHING];
}

/* 0118 版的三项回调是否齐全。缺一项时写一行原因（每种原因只写一次），调用方按
 * 未启用处理：不调取值与存值回调，也不调缺掉的未用回调。 */
static bool
d3d12_shader_cache_0118_complete(const struct d3d12_device *dev)
{
   const D3D12DDI_SHADERCACHE_CALLBACKS_0118 *cbs =
      &dev->shader_cache_callbacks_0118;

   if (cbs->pfnShaderCacheGetValueCb != NULL &&
       cbs->pfnShaderCacheStoreValueCb != NULL &&
       cbs->pfnShaderCacheUnusedValueCb != NULL)
      return true;
   D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: incomplete callbacks",
                  "d3d12_shader_cache: device %p enabled shader cache version "
                  "3 (0118) but its callback table is incomplete "
                  "(pfnShaderCacheGetValueCb=%s pfnShaderCacheStoreValueCb=%s "
                  "pfnShaderCacheUnusedValueCb=%s): the cache is treated as "
                  "disabled and no cache callback is called",
                  (void *)dev,
                  cbs->pfnShaderCacheGetValueCb != NULL ? "set" : "NULL",
                  cbs->pfnShaderCacheStoreValueCb != NULL ? "set" : "NULL",
                  cbs->pfnShaderCacheUnusedValueCb != NULL ? "set" : "NULL");
   return false;
}

/* 缓存可用（启用且交来了取值回调）。0118 版要求三项回调齐全。 */
static bool
d3d12_shader_cache_can_lookup(const struct d3d12_device *dev)
{
   if (!dev->shader_cache_enabled)
      return false;
   if (d3d12_shader_cache_version(dev) >=
       D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0)
      return d3d12_shader_cache_0118_complete(dev);
   return dev->shader_cache_callbacks.pfnShaderCacheGetValueCb != NULL;
}

/* 缓存可写（启用且交来了存值回调）。0118 版要求三项回调齐全。 */
static bool
d3d12_shader_cache_can_store(const struct d3d12_device *dev)
{
   if (!dev->shader_cache_enabled)
      return false;
   if (d3d12_shader_cache_version(dev) >=
       D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0)
      return d3d12_shader_cache_0118_complete(dev);
   return dev->shader_cache_callbacks.pfnShaderCacheStoreValueCb != NULL;
}

/* 0118 版回调的对象参数：建管线状态的入口拿到运行时句柄（pfnCreatePipelineState
 * 的第 4 个参数），按 DDI 的形状交 {Handle = 该句柄, Type =
 * D3D12DDI_HT_PIPELINE_STATE}。取值与未用回调用同一个构造。 */
static D3D12DDI_HANDLE_AND_TYPE
d3d12_shader_cache_rt_object_0118(D3D12DDI_HRTPIPELINESTATE hRTPipelineState)
{
   D3D12DDI_HANDLE_AND_TYPE hRTObject;

   memset(&hRTObject, 0, sizeof(hRTObject));
   hRTObject.Handle = hRTPipelineState.handle;
   hRTObject.Type = D3D12DDI_HT_PIPELINE_STATE;
   return hRTObject;
}

/* 0118 版的未用回调：一份值取回来了但没用上时告诉运行时。调用方已确认三项回调
 * 齐全。返回值只进日志：未用通知失败不影响本次按未命中编译。 */
static void
d3d12_shader_cache_unused_0118(struct d3d12_device *dev,
                               D3D12DDI_HANDLE_AND_TYPE hRTObject,
                               const struct d3d12_cache_key *key)
{
   HRESULT hr = dev->shader_cache_callbacks_0118.pfnShaderCacheUnusedValueCb(
      dev->hRTDevice, hRTObject, key->bytes, (SIZE_T)D3D12_CACHE_KEY_BYTES,
      D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAG_NONE);

   if (FAILED(hr))
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: unused callback failed",
                     "d3d12_shader_cache 0118: the unused-value callback "
                     "failed (hr=0x%08x), device %p, runtime pipeline state "
                     "hRTObject.Handle=%p, key %llu bytes: the value is still "
                     "treated as not usable and the shader is compiled",
                     (unsigned)hr, (void *)dev, (void *)hRTObject.Handle,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
}

/* 0118 版的查缓存：一次调用问两个值的长度，再一次取两份值，然后核元数据与
 * 反序列化目标代码。目标代码是 PanVK 的序列化字节（不带条目头），元数据是条目头
 * 加编译器版本。任何一步不符都按未命中处理、写一行原因，并调一次未用回调。查验
 * 通过（命中）而调用方随后没有换用的值，由调用方经
 * d3d12_shader_cache_note_value_unused 调未用回调，这里不调。
 *
 * hRTObject 的构造见 d3d12_shader_cache_rt_object_0118。 */
static bool
d3d12_shader_cache_lookup_0118(struct d3d12_device *dev,
                               D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                               const struct d3d12_cache_key *key,
                               void **out_shader,
                               struct d3d12_cache_pair_record *out_record)
{
   D3D12DDI_HANDLE_AND_TYPE hRTObject;
   D3D12DDI_SHADER_CACHE_VALUE object;
   D3D12DDI_SHADER_CACHE_VALUE metadata;
   unsigned char *object_buf = NULL;
   unsigned char *metadata_buf = NULL;
   SIZE_T object_capacity, metadata_capacity;
   enum d3d12_cache_check check;
   void *shader = NULL;
   HRESULT hr;
   HRESULT result;
   bool no_backend;

   hRTObject = d3d12_shader_cache_rt_object_0118(hRTPipelineState);
   memset(&object, 0, sizeof(object));
   memset(&metadata, 0, sizeof(metadata));

   /* 第一步：两份值都传空指针，回调只写各自需要的长度。 */
   d3d12_shader_cache_log_key("d3d12_shader_cache_lookup 0118", key);
   hr = dev->shader_cache_callbacks_0118.pfnShaderCacheGetValueCb(
      dev->hRTDevice, hRTObject, key->bytes, (SIZE_T)D3D12_CACHE_KEY_BYTES,
      D3D12DDI_SHADER_CACHE_GET_VALUE_FLAG_NONE, &object, &metadata, NULL, NULL);
   if (hr == DXGI_ERROR_NOT_FOUND) {
      /* 运行时的缓存里没有这个键：按未命中处理。0118 版另告诉运行时这份值没有
       * 用上（运行时的缓存统计与 PSDB 需要这一次通知）。 */
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_MISSES, false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: no value",
                     "d3d12_shader_cache_lookup: shader cache 0118: the runtime "
                     "has no value for the key (hr=0x%08x, DXGI_ERROR_NOT_FOUND), "
                     "device %p, key %llu bytes: miss, the shader is compiled",
                     (unsigned)hr, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }
   if (FAILED(hr)) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: get value failed",
                     "d3d12_shader_cache_lookup: shader cache 0118: the runtime "
                     "get-value callback failed (hr=0x%08x), device %p, key %llu "
                     "bytes, first call with no buffers: miss, the shader is "
                     "compiled",
                     (unsigned)hr, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }
   if (object.ValueSize == 0 ||
       object.ValueSize > D3D12_SHADER_CACHE_MAX_PAYLOAD_BYTES ||
       metadata.ValueSize != D3D12_CACHE_METADATA_BYTES) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: value sizes",
                     "d3d12_shader_cache_lookup: shader cache 0118: the runtime "
                     "reported object code %llu bytes (limit %llu) and compiler "
                     "metadata %llu bytes (expected %llu) for key %llu bytes, "
                     "device %p: miss, the shader is compiled",
                     (unsigned long long)object.ValueSize,
                     (unsigned long long)D3D12_SHADER_CACHE_MAX_PAYLOAD_BYTES,
                     (unsigned long long)metadata.ValueSize,
                     (unsigned long long)D3D12_CACHE_METADATA_BYTES,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES, (void *)dev);
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }

   object_capacity = object.ValueSize;
   metadata_capacity = metadata.ValueSize;
   object_buf = malloc(object_capacity);
   metadata_buf = malloc(metadata_capacity);
   if (object_buf == NULL || metadata_buf == NULL) {
      free(object_buf);
      free(metadata_buf);
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: value buffer",
                     "d3d12_shader_cache_lookup: shader cache 0118: cannot "
                     "allocate the value buffers (%llu object code bytes, %llu "
                     "metadata bytes), device %p, key %llu bytes: miss, the "
                     "shader is compiled",
                     (unsigned long long)object_capacity,
                     (unsigned long long)metadata_capacity, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }

   /* 第二步：两份值一次取回。ValueSize 入参是容量，出参是实际长度。 */
   object.pValue = object_buf;
   metadata.pValue = metadata_buf;
   hr = dev->shader_cache_callbacks_0118.pfnShaderCacheGetValueCb(
      dev->hRTDevice, hRTObject, key->bytes, (SIZE_T)D3D12_CACHE_KEY_BYTES,
      D3D12DDI_SHADER_CACHE_GET_VALUE_FLAG_NONE, &object, &metadata, NULL, NULL);
   if (FAILED(hr)) {
      free(object_buf);
      free(metadata_buf);
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: second get value failed",
                     "d3d12_shader_cache_lookup: shader cache 0118: the runtime "
                     "get-value callback failed after reporting sizes "
                     "(hr=0x%08x), device %p, key %llu bytes, first call asked "
                     "for %llu object code bytes and %llu metadata bytes: miss, "
                     "the shader is compiled",
                     (unsigned)hr, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES,
                     (unsigned long long)object_capacity,
                     (unsigned long long)metadata_capacity);
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }
   if (object.ValueSize != object_capacity ||
       metadata.ValueSize != metadata_capacity) {
      free(object_buf);
      free(metadata_buf);
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: value length changed",
                     "d3d12_shader_cache_lookup: shader cache 0118: a value "
                     "length changed between the two calls (object code %llu "
                     "then %llu bytes, metadata %llu then %llu bytes), device "
                     "%p, key %llu bytes: miss, the shader is compiled",
                     (unsigned long long)object_capacity,
                     (unsigned long long)object.ValueSize,
                     (unsigned long long)metadata_capacity,
                     (unsigned long long)metadata.ValueSize, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }

   /* 先核元数据（条目头、键的完整副本、编译器版本），再动目标代码。 */
   check = d3d12_cache_metadata_check(
      metadata_buf, (size_t)metadata.ValueSize, key,
      d3d12_asd_compiler_version());
   if (check != D3D12_CACHE_CHECK_OK) {
      free(object_buf);
      free(metadata_buf);
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: metadata check failed",
                     "d3d12_shader_cache_lookup: shader cache 0118: the compiler "
                     "metadata check failed: %s, device %p, key %llu bytes, "
                     "metadata %llu bytes, object code %llu bytes: miss, the "
                     "shader is compiled",
                     d3d12_cache_check_name(check), (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES,
                     (unsigned long long)metadata.ValueSize,
                     (unsigned long long)object.ValueSize);
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }

   if (out_record != NULL)
      d3d12_cache_header_read_pair(metadata_buf, (size_t)metadata.ValueSize,
                                   out_record);

   /* 读回经后端表的 shader_deserialize；表项为空（不带 PanVK 的档）时与反序列化
    * 失败同样按未命中处理，写"没有 PanVK 一侧"的原因行。 */
   no_backend =
      dev->backend == NULL || dev->backend->shader->shader_deserialize == NULL;
   if (no_backend)
      result = E_FAIL;
   else
      result = dev->backend->shader->shader_deserialize(
         dev, object_buf, (size_t)object.ValueSize, &shader);
   free(object_buf);
   free(metadata_buf);
   if (FAILED(result) || shader == NULL) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      if (!no_backend) {
         D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: deserialize failed",
                        "d3d12_shader_cache_lookup: shader cache 0118: the "
                        "serialized shader (%llu bytes) did not deserialize "
                        "(HRESULT 0x%08lx), device %p, key %llu bytes: miss, the "
                        "shader is compiled",
                        (unsigned long long)object_capacity,
                        (unsigned long)result, (void *)dev,
                        (unsigned long long)D3D12_CACHE_KEY_BYTES);
      } else {
         D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: no PanVK backend",
                        "d3d12_shader_cache_lookup: shader cache 0118: this build "
                        "has no PanVK device backend (the DLL links no Vulkan "
                        "driver), object code %llu bytes, device %p, key %llu "
                        "bytes: miss, the shader is compiled",
                        (unsigned long long)object_capacity, (void *)dev,
                        (unsigned long long)D3D12_CACHE_KEY_BYTES);
      }
      d3d12_shader_cache_unused_0118(dev, hRTObject, key);
      return false;
   }

   d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_HITS, false);
   *out_shader = shader;
   return true;
}

/* 取运行时给的预置哈希：键的前 16 字节就是建着色器参数的 ShaderCodeHash
 * （d3d12_cache_rules.h 的键偏移 0）。DDI 的 pPrecomputedHash 是查找用的摘要，
 * 键的唯一性由 pKey 承担，两者都按原值交给运行时。 */
static D3D12DDI_SHADERCACHE_HASH
d3d12_shader_cache_hash(const struct d3d12_cache_key *key)
{
   D3D12DDI_SHADERCACHE_HASH hash;

   memset(&hash, 0, sizeof(hash));
   memcpy(hash.Hash, key->bytes + D3D12_CACHE_KEY_OFF_HASH,
          D3D12_CACHE_HASH_BYTES);
   return hash;
}

/* 详细档下记一行整份键的摘要。阶段键的日志行只印键的前 8 字节（ShaderCodeHash
 * 的前半），同一份着色器配不同根签名时两行看起来相同；这里按整份 1884 字节算
 * 一个 64 位 FNV-1a 值，查询与存入两侧各写一行，开发板比对两行的值即可判断两侧
 * 是不是同一个键。关掉详细档时不算也不写。 */
static void
d3d12_shader_cache_log_key(const char *where, const struct d3d12_cache_key *key)
{
   uint64_t digest = 0xcbf29ce484222325ull;
   unsigned stage;
   size_t i;

   if (!d3d12_log_verbose_enabled())
      return;
   for (i = 0; i < D3D12_CACHE_KEY_BYTES; i++) {
      digest ^= key->bytes[i];
      digest *= 0x100000001b3ull;
   }
   stage = key->bytes[D3D12_CACHE_KEY_OFF_STAGE];
   d3d12_log_verbose("%s: stage %u key digest %016llx", where, stage,
                     (unsigned long long)digest);
}

bool
d3d12_shader_cache_lookup(struct d3d12_device *dev,
                          D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                          const struct d3d12_cache_key *key, void **out_shader)
{
   return d3d12_shader_cache_lookup_paired(dev, hRTPipelineState, key,
                                           out_shader, NULL);
}

bool
d3d12_shader_cache_lookup_paired(struct d3d12_device *dev,
                                 D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                                 const struct d3d12_cache_key *key,
                                 void **out_shader,
                                 struct d3d12_cache_pair_record *out_record)
{
   D3D12DDI_SHADERCACHE_HASH hash;
   D3D12DDI_HRTPIPELINESTATE hPSO;
   SIZE_T value_len = 0;
   SIZE_T capacity;
   unsigned char *value;
   void *shader = NULL;
   enum d3d12_cache_check check;
   HRESULT hr;
   HRESULT result;
   bool no_backend;

   if (out_shader != NULL)
      *out_shader = NULL;
   if (out_record != NULL) {
      out_record->kind = D3D12_CACHE_PAIR_NONE;
      out_record->noperspective = 0u;
   }
   if (dev == NULL || key == NULL || out_shader == NULL) {
      d3d12_log_once("d3d12_shader_cache_lookup", "invalid argument",
                     "d3d12_shader_cache_lookup: invalid argument: device is "
                     "%s, key is %s, out_shader is %s, the runtime is not "
                     "called and the caller compiles as on a miss",
                     dev == NULL ? "NULL" : "valid",
                     key == NULL ? "NULL" : "valid",
                     out_shader == NULL ? "NULL" : "valid");
      return false;
   }
   if (!d3d12_shader_cache_can_lookup(dev)) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_DISABLED,
                                   true);
      return false;
   }

   d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_LOOKUPS, true);
   /* 0118 版走两份值的路径；0021 版（与未启用 0118 的旧运行时）走下面的单个值
    * 路径，行为。 */
   if (d3d12_shader_cache_version(dev) >=
       D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0)
      return d3d12_shader_cache_lookup_0118(dev, hRTPipelineState, key,
                                            out_shader, out_record);
   hash = d3d12_shader_cache_hash(key);
   /* 0021 版的回调也收一个管线状态句柄，本模块按空值交，与接入 0118 之前相同
    * （运行时的缓存查找按键进行，句柄只作标识）。 */
   memset(&hPSO, 0, sizeof(hPSO));

   /* 第一步：空指针只问长度。 */
   d3d12_shader_cache_log_key("d3d12_shader_cache_lookup", key);
   hr = dev->shader_cache_callbacks.pfnShaderCacheGetValueCb(
      dev->hRTDevice, hPSO, &hash, key->bytes, (SIZE_T)D3D12_CACHE_KEY_BYTES,
      NULL, &value_len);
   if (hr == DXGI_ERROR_NOT_FOUND) {
      /* 运行时的缓存里没有这个键（DXGI_ERROR_NOT_FOUND，开发板实测
       * 0x887A0002）：普通的未命中，不写原因行。 */
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_MISSES, false);
      return false;
   }
   if (FAILED(hr)) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      d3d12_log_once("d3d12_shader_cache_lookup", "get value failed",
                     "d3d12_shader_cache_lookup: the runtime get-value callback "
                     "failed (hr=0x%08x), device %p, key %llu bytes, first call "
                     "with no buffer: the cache is treated as a miss and the "
                     "shader is compiled",
                     (unsigned)hr, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      return false;
   }
   if (value_len == 0) {
      /* 回调成功而报出的长度是 0：也按普通的未命中处理，不写原因行（运行时对
       * 没有的键通常返回 DXGI_ERROR_NOT_FOUND，上面已按同一口径计）。 */
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_MISSES, false);
      return false;
   }
   if (value_len > D3D12_SHADER_CACHE_MAX_VALUE_BYTES) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      d3d12_log_once("d3d12_shader_cache_lookup", "value length out of range",
                     "d3d12_shader_cache_lookup: the runtime reported %llu "
                     "value bytes for key %llu bytes, device %p, the limit is "
                     "%llu bytes: the cache is treated as a miss and the shader "
                     "is compiled",
                     (unsigned long long)value_len,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES, (void *)dev,
                     (unsigned long long)D3D12_SHADER_CACHE_MAX_VALUE_BYTES);
      return false;
   }

   value = malloc(value_len);
   if (value == NULL) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      d3d12_log_once("d3d12_shader_cache_lookup", "value buffer",
                     "d3d12_shader_cache_lookup: cannot allocate %llu value "
                     "bytes for key %llu bytes, device %p: the cache is treated "
                     "as a miss and the shader is compiled",
                     (unsigned long long)value_len,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES, (void *)dev);
      return false;
   }

   /* 第二步：取值。*pValueLen 入参是容量（第一步问到的长度），出参是实际长度。 */
   capacity = value_len;
   hr = dev->shader_cache_callbacks.pfnShaderCacheGetValueCb(
      dev->hRTDevice, hPSO, &hash, key->bytes, (SIZE_T)D3D12_CACHE_KEY_BYTES,
      value, &value_len);
   if (hr == DXGI_ERROR_NOT_FOUND) {
      /* 第一次报出了长度、取值时却回没有这个键：与第一步同一条规则，按普通的
       * 未命中计，不写原因行。 */
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_MISSES, false);
      free(value);
      return false;
   }
   if (FAILED(hr)) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      d3d12_log_once("d3d12_shader_cache_lookup", "second get value failed",
                     "d3d12_shader_cache_lookup: the runtime get-value callback "
                     "failed on the second call (hr=0x%08x), device %p, key %llu "
                     "bytes, first call asked for %llu bytes: the cache is "
                     "treated as a miss and the shader is compiled",
                     (unsigned)hr, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES,
                     (unsigned long long)capacity);
      free(value);
      return false;
   }
   if (value_len != capacity) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      d3d12_log_once("d3d12_shader_cache_lookup", "value length changed",
                     "d3d12_shader_cache_lookup: the value length changed "
                     "between the two calls (first %llu bytes, second %llu "
                     "bytes, capacity %llu bytes), device %p, key %llu bytes: "
                     "the cache is treated as a miss and the shader is compiled",
                     (unsigned long long)capacity, (unsigned long long)value_len,
                     (unsigned long long)capacity, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      free(value);
      return false;
   }

   /* 先核条目头与键的完整副本，再动后面的序列化字节。 */
   check = d3d12_cache_header_check(value, (size_t)value_len, key);
   if (check != D3D12_CACHE_CHECK_OK) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      d3d12_log_once("d3d12_shader_cache_lookup",
                     d3d12_cache_check_name(check),
                     "d3d12_shader_cache_lookup: the entry header check failed: "
                     "%s, device %p, key %llu bytes, value %llu bytes: the cache "
                     "is treated as a miss and the shader is compiled",
                     d3d12_cache_check_name(check), (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES,
                     (unsigned long long)value_len);
      free(value);
      return false;
   }
   if (value_len <= D3D12_CACHE_HEADER_BYTES) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      d3d12_log_once("d3d12_shader_cache_lookup", "no shader bytes",
                     "d3d12_shader_cache_lookup: the value is exactly the entry "
                     "header (%llu bytes = 0 x %llu payload) for key %llu bytes, "
                     "device %p: the cache is treated as a miss and the shader is "
                     "compiled",
                     (unsigned long long)value_len,
                     (unsigned long long)D3D12_CACHE_HEADER_BYTES,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES, (void *)dev);
      free(value);
      return false;
   }
   if (out_record != NULL)
      d3d12_cache_header_read_pair(value, (size_t)value_len, out_record);

   /* 读回经后端表的 shader_deserialize；表项为空（不带 PanVK 的档）时与反序列化
    * 失败同样按未命中处理，写"没有 PanVK 一侧"的原因行。 */
   no_backend =
      dev->backend == NULL || dev->backend->shader->shader_deserialize == NULL;
   if (no_backend)
      result = E_FAIL;
   else
      result = dev->backend->shader->shader_deserialize(
         dev, value + D3D12_CACHE_HEADER_BYTES,
         (size_t)(value_len - D3D12_CACHE_HEADER_BYTES), &shader);
   free(value);
   if (FAILED(result) || shader == NULL) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_LOOKUP_FAILURES, false);
      if (no_backend) {
         d3d12_log_once("d3d12_shader_cache_lookup", "no PanVK backend",
                        "d3d12_shader_cache_lookup: this build has no PanVK "
                        "device backend (the DLL links no Vulkan driver), the "
                        "value is %llu bytes after the %llu-byte header, device "
                        "%p, key %llu bytes: the cache is treated as a miss and "
                        "the shader is compiled",
                        (unsigned long long)(value_len -
                                             D3D12_CACHE_HEADER_BYTES),
                        (unsigned long long)D3D12_CACHE_HEADER_BYTES,
                        (void *)dev, (unsigned long long)D3D12_CACHE_KEY_BYTES);
      } else {
         d3d12_log_once("d3d12_shader_cache_lookup", "deserialize failed",
                        "d3d12_shader_cache_lookup: the serialized shader (%llu "
                        "bytes after the %llu-byte header) did not deserialize "
                        "(HRESULT 0x%08lx), device %p, key %llu bytes: the cache "
                        "is treated as a miss and the shader is compiled",
                        (unsigned long long)(value_len -
                                             D3D12_CACHE_HEADER_BYTES),
                        (unsigned long long)D3D12_CACHE_HEADER_BYTES,
                        (unsigned long)result, (void *)dev,
                        (unsigned long long)D3D12_CACHE_KEY_BYTES);
      }
      return false;
   }

   d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_HITS, false);
   *out_shader = shader;
   return true;
}

/* 准备 0118 版的两份值：目标代码 = 序列化字节原样（不带条目头），元数据 = 条目头
 * 加编译器版本。两份都按自包含的缓冲交出，不引用着色器或管线状态。失败时写一行
 * 原因、计入存失败，已分配的部分释放。 */
static bool
d3d12_shader_cache_prepare_0118(struct d3d12_device *dev,
                                const struct d3d12_cache_key *key,
                                const struct d3d12_cache_pair_record *record,
                                const struct blob *payload,
                                struct d3d12_shader_cache_store_item *out)
{
   unsigned char *object;
   unsigned char *metadata;

   object = malloc(payload->size);
   metadata = malloc(D3D12_CACHE_METADATA_BYTES);
   if (object == NULL || metadata == NULL) {
      free(object);
      free(metadata);
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   true);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: store value buffer",
                     "d3d12_shader_cache_store: shader cache 0118: cannot "
                     "allocate the %llu-byte object code and %llu-byte metadata "
                     "buffers, device %p, key %llu bytes: nothing is stored and "
                     "the compiled shader is still used",
                     (unsigned long long)payload->size,
                     (unsigned long long)D3D12_CACHE_METADATA_BYTES, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      return false;
   }
   memcpy(object, payload->data, payload->size);
   if (d3d12_cache_metadata_write_pair(metadata, D3D12_CACHE_METADATA_BYTES,
                                       key, record,
                                       d3d12_asd_compiler_version()) !=
       D3D12_CACHE_METADATA_BYTES) {
      free(object);
      free(metadata);
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   true);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: metadata write",
                     "d3d12_shader_cache_store: shader cache 0118: the %llu-byte "
                     "compiler metadata did not fit the header and the compiler "
                     "version, device %p, key %llu bytes: nothing is stored and "
                     "the compiled shader is still used",
                     (unsigned long long)D3D12_CACHE_METADATA_BYTES, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      return false;
   }
   p_atomic_add(&d3d12_shader_cache_live_allocs, 2);

   out->hash = d3d12_shader_cache_hash(key);
   out->key = *key;
   out->value = object;
   out->total = payload->size;
   out->metadata = metadata;
   out->metadata_total = D3D12_CACHE_METADATA_BYTES;
   return true;
}

/* 准备存入项：在管线创建的调用线程上完成着色器序列化、写条目头与计算哈希，
 * 使存入项自包含。项里只带运行时的管线状态句柄值，不引用着色器对象与管线状态
 * 对象。 */
static bool
d3d12_shader_cache_prepare(struct d3d12_device *dev,
                           D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                           const struct d3d12_cache_key *key,
                           const struct d3d12_cache_pair_record *record,
                           void *shader,
                           struct d3d12_shader_cache_store_item *out)
{
   struct blob payload;
   unsigned char *value = NULL;
   size_t total;
   HRESULT result;
   bool no_backend;

   memset(out, 0, sizeof(*out));
   out->hRTPipelineState = hRTPipelineState;
   blob_init(&payload);
   /* 序列化经后端表的 shader_serialize；表项为空（不带 PanVK 的档）时与序列化
    * 失败同样不存，写"没有 PanVK 一侧"的原因行。 */
   no_backend = dev->backend == NULL || dev->backend->shader->shader_serialize == NULL;
   if (no_backend)
      result = E_FAIL;
   else
      result = dev->backend->shader->shader_serialize(dev, shader, &payload);
   if (FAILED(result) || payload.size == 0) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   true);
      if (no_backend) {
         d3d12_log_once("d3d12_shader_cache_store", "no PanVK backend",
                        "d3d12_shader_cache_store: this build has no PanVK "
                        "device backend (the DLL links no Vulkan driver), "
                        "inline, shader %p, device %p, key %llu bytes: nothing "
                        "is stored and the compiled shader is still used",
                        shader, (void *)dev,
                        (unsigned long long)D3D12_CACHE_KEY_BYTES);
      } else {
         d3d12_log_once("d3d12_shader_cache_store", "serialize failed",
                        "d3d12_shader_cache_store: the shader %p did not "
                        "serialize (HRESULT 0x%08lx, %llu bytes), inline, device "
                        "%p, key %llu bytes: nothing is stored and the compiled "
                        "shader is still used",
                        shader, (unsigned long)result,
                        (unsigned long long)payload.size, (void *)dev,
                        (unsigned long long)D3D12_CACHE_KEY_BYTES);
      }
      blob_finish(&payload);
      return false;
   }
   if (payload.size > D3D12_SHADER_CACHE_MAX_PAYLOAD_BYTES) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   true);
      d3d12_log_once("d3d12_shader_cache_store", "value too large",
                     "d3d12_shader_cache_store: the serialized shader %p is %llu "
                     "bytes, the payload limit is %llu bytes, inline, device %p, "
                     "key %llu bytes: nothing is stored and the compiled shader "
                     "is still used",
                     shader, (unsigned long long)payload.size,
                     (unsigned long long)D3D12_SHADER_CACHE_MAX_PAYLOAD_BYTES,
                     (void *)dev, (unsigned long long)D3D12_CACHE_KEY_BYTES);
      blob_finish(&payload);
      return false;
   }

   /* 0118 版存两份值：目标代码与编译器元数据。0021 版存下面一份带条目头的值，
    * 行为。 */
   if (d3d12_shader_cache_version(dev) >=
       D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0) {
      bool ok =
         d3d12_shader_cache_prepare_0118(dev, key, record, &payload, out);

      blob_finish(&payload);
      return ok;
   }

   total = D3D12_CACHE_HEADER_BYTES + payload.size;
   value = malloc(total);
   if (value == NULL) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   true);
      d3d12_log_once("d3d12_shader_cache_store", "value buffer",
                     "d3d12_shader_cache_store: cannot allocate %llu value bytes "
                     "(header %llu + shader %llu) for key %llu bytes, inline, "
                     "device %p: nothing is stored and the compiled shader is "
                     "still used",
                     (unsigned long long)total,
                     (unsigned long long)D3D12_CACHE_HEADER_BYTES,
                     (unsigned long long)payload.size,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES, (void *)dev);
      blob_finish(&payload);
      return false;
   }
   p_atomic_inc(&d3d12_shader_cache_live_allocs);

   if (d3d12_cache_header_write_pair(value, total, key, record) !=
       D3D12_CACHE_HEADER_BYTES) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   true);
      d3d12_log_once("d3d12_shader_cache_store", "header write",
                     "d3d12_shader_cache_store: the entry header (%llu bytes) "
                     "did not fit into the %llu-byte value, inline, device %p, "
                     "key %llu bytes: nothing is stored and the compiled shader "
                     "is still used",
                     (unsigned long long)D3D12_CACHE_HEADER_BYTES,
                     (unsigned long long)total, (void *)dev,
                     (unsigned long long)D3D12_CACHE_KEY_BYTES);
      free(value);
      p_atomic_dec(&d3d12_shader_cache_live_allocs);
      blob_finish(&payload);
      return false;
   }
   memcpy(value + D3D12_CACHE_HEADER_BYTES, payload.data, payload.size);
   blob_finish(&payload);

   out->hash = d3d12_shader_cache_hash(key);
   out->key = *key;
   out->value = value;
   out->total = total;
   return true;
}

static void
d3d12_shader_cache_item_finish(struct d3d12_shader_cache_store_item *item)
{
   if (item->value != NULL) {
      free(item->value);
      item->value = NULL;
      p_atomic_dec(&d3d12_shader_cache_live_allocs);
   }
   if (item->metadata != NULL) {
      free(item->metadata);
      item->metadata = NULL;
      p_atomic_dec(&d3d12_shader_cache_live_allocs);
   }
}

/* 提交存入项：调用运行时的存值回调并按返回值原子计数；不持有计数表锁。 */
static bool
d3d12_shader_cache_commit(struct d3d12_device *dev,
                          const struct d3d12_shader_cache_store_item *item,
                          bool on_bgp_thread)
{
   D3D12DDI_SHADERCACHE_HASH hash;
   D3D12DDI_HRTPIPELINESTATE hPSO;
   HRESULT hr;

   if (dev == NULL || item == NULL || item->value == NULL ||
       !d3d12_shader_cache_can_store(dev)) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   false);
      return false;
   }

   /* 0118 版一次存两份值：目标代码与编译器元数据。 */
   if (d3d12_shader_cache_version(dev) >=
          D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0 &&
       item->metadata != NULL) {
      D3D12DDI_HANDLE_AND_TYPE hRTObject;
      D3D12DDI_SHADER_CACHE_VALUE object;
      D3D12DDI_SHADER_CACHE_VALUE metadata;

      memset(&hRTObject, 0, sizeof(hRTObject));
      hRTObject.Handle = item->hRTPipelineState.handle;
      hRTObject.Type = D3D12DDI_HT_PIPELINE_STATE;
      object.pValue = item->value;
      object.ValueSize = (SIZE_T)item->total;
      metadata.pValue = item->metadata;
      metadata.ValueSize = (SIZE_T)item->metadata_total;
      d3d12_shader_cache_log_key("d3d12_shader_cache_store 0118", &item->key);
      hr = dev->shader_cache_callbacks_0118.pfnShaderCacheStoreValueCb(
         dev->hRTDevice, hRTObject, item->key.bytes,
         (SIZE_T)D3D12_CACHE_KEY_BYTES, &object, &metadata);
      if (hr == DXGI_ERROR_ALREADY_EXISTS) {
         d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORES,
                                      false);
         return true;
      }
      if (FAILED(hr)) {
         d3d12_shader_cache_count_inc(
            dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES, false);
         D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: store value failed",
                        on_bgp_thread ? "shader cache 0118: store value failed "
                                        "(background)"
                                      : "shader cache 0118: store value failed "
                                        "(inline)",
                        "d3d12_shader_cache_store: shader cache 0118: the runtime "
                        "store-value callback failed (hr=0x%08x), %s, device %p, "
                        "key %llu bytes, object code %llu bytes, metadata %llu "
                        "bytes: nothing is stored and the compiled shader is "
                        "still used",
                        (unsigned)hr,
                        on_bgp_thread ? "on the background thread" : "inline",
                        (void *)dev,
                        (unsigned long long)D3D12_CACHE_KEY_BYTES,
                        (unsigned long long)item->total,
                        (unsigned long long)item->metadata_total);
         return false;
      }
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORES, false);
      return true;
   }
   if (d3d12_shader_cache_version(dev) >=
       D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0) {
      /* 0118 版必须有元数据值；到这里说明准备阶段没给出，按存失败处理，不落到
       * 0021 的回调上。 */
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   false);
      D3D12_SHADER_CACHE_LOG_0118("shader cache 0118: no metadata value",
                     "d3d12_shader_cache_store: shader cache 0118: the store "
                     "item has no compiler metadata value, device %p, key %llu "
                     "bytes: nothing is stored and the compiled shader is still "
                     "used",
                     (void *)dev, (unsigned long long)D3D12_CACHE_KEY_BYTES);
      return false;
   }

   hash = item->hash;
   memset(&hPSO, 0, sizeof(hPSO));
   d3d12_shader_cache_log_key("d3d12_shader_cache_store", &item->key);
   hr = dev->shader_cache_callbacks.pfnShaderCacheStoreValueCb(
      dev->hRTDevice, hPSO, &hash, item->key.bytes,
      (SIZE_T)D3D12_CACHE_KEY_BYTES, item->value, (SIZE_T)item->total);
   if (hr == DXGI_ERROR_ALREADY_EXISTS) {
      /* 该键在运行时的缓存里已有条目（DXGI_ERROR_ALREADY_EXISTS，开发板实测
       * 0x887A0036）：资料把这一项记为"同键的条目已存在"，不是失败；键相同表示
       * 同一组编译输入，按"条目已存在"计入存入，不写原因行。 */
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORES, false);
      return true;
   }
   if (FAILED(hr)) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORE_FAILURES,
                                   false);
      /* 后台线程与调用线程各自使用独立的原因键，避免一次即时失败屏蔽后续后台
       * 线程失败的原因输出（反之亦然）。 */
      d3d12_log_once("d3d12_shader_cache_store",
                     on_bgp_thread ? "store value failed (background)"
                                   : "store value failed (inline)",
                     "d3d12_shader_cache_store: the runtime store-value "
                     "callback failed (hr=0x%08x), %s, device %p, key %llu "
                     "bytes, value %llu bytes (header %llu + shader %llu): "
                     "nothing is stored and the compiled shader is still used",
                     (unsigned)hr,
                     on_bgp_thread ? "on the background thread" : "inline",
                     (void *)dev, (unsigned long long)D3D12_CACHE_KEY_BYTES,
                     (unsigned long long)item->total,
                     (unsigned long long)D3D12_CACHE_HEADER_BYTES,
                     (unsigned long long)(item->total -
                                          D3D12_CACHE_HEADER_BYTES));
      return false;
   }

   d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_STORES, false);
   return true;
}

static void *
d3d12_shader_cache_bgp_clone(void *payload)
{
   const struct d3d12_shader_cache_store_item *src =
      (const struct d3d12_shader_cache_store_item *)payload;
   struct d3d12_shader_cache_store_item *copy;

   if (src == NULL || src->value == NULL || src->total == 0)
      return NULL;

   copy = (struct d3d12_shader_cache_store_item *)malloc(sizeof(*copy));
   if (copy == NULL)
      return NULL;
   memset(copy, 0, sizeof(*copy));
   copy->value = (unsigned char *)malloc(src->total);
   if (copy->value == NULL) {
      free(copy);
      return NULL;
   }
   p_atomic_add(&d3d12_shader_cache_live_allocs, 2);
   if (src->metadata != NULL) {
      copy->metadata = (unsigned char *)malloc(src->metadata_total);
      if (copy->metadata == NULL) {
         free(copy->value);
         free(copy);
         p_atomic_dec(&d3d12_shader_cache_live_allocs);
         p_atomic_dec(&d3d12_shader_cache_live_allocs);
         return NULL;
      }
      p_atomic_inc(&d3d12_shader_cache_live_allocs);
      copy->metadata_total = src->metadata_total;
      memcpy(copy->metadata, src->metadata, src->metadata_total);
   }
   copy->hash = src->hash;
   copy->key = src->key;
   copy->hRTPipelineState = src->hRTPipelineState;
   copy->total = src->total;
   memcpy(copy->value, src->value, src->total);
   return copy;
}

static void
d3d12_shader_cache_bgp_run(struct d3d12_device *dev, void *copy)
{
   const struct d3d12_shader_cache_store_item *item =
      (const struct d3d12_shader_cache_store_item *)copy;

   d3d12_shader_cache_commit(dev, item, true);
}

static void
d3d12_shader_cache_bgp_drop(void *copy)
{
   struct d3d12_shader_cache_store_item *item =
      (struct d3d12_shader_cache_store_item *)copy;

   if (item == NULL)
      return;
   if (item->value != NULL) {
      free(item->value);
      item->value = NULL;
      p_atomic_dec(&d3d12_shader_cache_live_allocs);
   }
   if (item->metadata != NULL) {
      free(item->metadata);
      item->metadata = NULL;
      p_atomic_dec(&d3d12_shader_cache_live_allocs);
   }
   free(item);
   p_atomic_dec(&d3d12_shader_cache_live_allocs);
}

static const struct d3d12_bgp_ops d3d12_shader_cache_bgp_ops = {
   .clone = d3d12_shader_cache_bgp_clone,
   .run = d3d12_shader_cache_bgp_run,
   .drop = d3d12_shader_cache_bgp_drop,
};

bool
d3d12_shader_cache_store(struct d3d12_device *dev,
                         D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                         const struct d3d12_cache_key *key, void *shader)
{
   return d3d12_shader_cache_store_paired(dev, hRTPipelineState, key, shader,
                                          NULL);
}

bool
d3d12_shader_cache_store_paired(struct d3d12_device *dev,
                                D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                                const struct d3d12_cache_key *key, void *shader,
                                const struct d3d12_cache_pair_record *record)
{
   struct d3d12_shader_cache_store_item item;
   enum d3d12_bgp_submit_result submit_res;
   bool ok;

   if (dev == NULL || key == NULL || shader == NULL) {
      d3d12_log_once("d3d12_shader_cache_store", "invalid argument",
                     "d3d12_shader_cache_store: invalid argument: device is %s, "
                     "key is %s, shader is %s, nothing is stored and the "
                     "compiled shader is still used",
                     dev == NULL ? "NULL" : "valid",
                     key == NULL ? "NULL" : "valid",
                     shader == NULL ? "NULL" : "valid");
      return false;
   }
   if (!d3d12_shader_cache_can_store(dev)) {
      d3d12_shader_cache_count_inc(dev, D3D12_SHADER_CACHE_COUNT_DISABLED,
                                   true);
      return false;
   }

   if (!d3d12_shader_cache_prepare(dev, hRTPipelineState, key, record, shader,
                                   &item))
      return false;

   /* 排队前在计数表中为设备占槽，确保后台线程先于 d3d12_bgp_submit 返回执行
    * 时能找到对应表项。 */
   d3d12_shader_cache_touch_state(dev);
   submit_res = d3d12_bgp_submit(dev, &d3d12_shader_cache_bgp_ops, &item);
   if (submit_res == D3D12_BGP_QUEUED) {
      d3d12_shader_cache_count_inc(
         dev, D3D12_SHADER_CACHE_COUNT_DEFERRED_STORES, false);
      d3d12_shader_cache_item_finish(&item);
      return true;
   }

   ok = d3d12_shader_cache_commit(dev, &item, false);
   d3d12_shader_cache_item_finish(&item);
   return ok;
}

void
d3d12_shader_cache_note_hits_discarded(struct d3d12_device *dev,
                                       unsigned stage_hits, bool pair_mismatch)
{
   struct d3d12_shader_cache_state *state;

   if (dev == NULL)
      return;
   /* 两段的命中已各计一次；没有换用时这些段按未命中重编，计数随之从命中移到
    * 未命中，汇总行的命中数只含真正换用的段。 */
   AcquireSRWLockExclusive(&d3d12_shader_cache_lock);
   state = d3d12_shader_cache_find_locked(dev);
   if (state != NULL) {
      uint64_t hits = p_atomic_read(&state->counts.hits);
      uint64_t moved = stage_hits < hits ? stage_hits : hits;

      p_atomic_add(&state->counts.hits, (uint64_t)0 - moved);
      p_atomic_add(&state->counts.misses, moved);
      if (pair_mismatch)
         p_atomic_inc(&state->counts.pair_mismatches);
   }
   ReleaseSRWLockExclusive(&d3d12_shader_cache_lock);
}

void
d3d12_shader_cache_note_value_unused(struct d3d12_device *dev,
                                     D3D12DDI_HRTPIPELINESTATE hRTPipelineState,
                                     const struct d3d12_cache_key *key)
{
   /* 命中后被放弃的值同样是"取回了但没有用上"：与查验失败时一样告诉运行时这份
    * 值可以释放。0021 版的回调表没有这一项。 */
   if (dev == NULL || key == NULL || !dev->shader_cache_enabled)
      return;
   if (d3d12_shader_cache_version(dev) <
       D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0)
      return;
   if (!d3d12_shader_cache_0118_complete(dev))
      return;
   d3d12_shader_cache_unused_0118(
      dev, d3d12_shader_cache_rt_object_0118(hRTPipelineState), key);
}

void
d3d12_shader_cache_counts(struct d3d12_device *dev,
                          struct d3d12_shader_cache_counts *out)
{
   struct d3d12_shader_cache_state *state;

   if (out == NULL)
      return;
   memset(out, 0, sizeof(*out));
   if (dev == NULL)
      return;
   AcquireSRWLockShared(&d3d12_shader_cache_lock);
   state = d3d12_shader_cache_find_locked(dev);
   if (state != NULL)
      d3d12_shader_cache_read_counts_locked(state, out);
   ReleaseSRWLockShared(&d3d12_shader_cache_lock);
}

void
d3d12_shader_cache_finish(struct d3d12_device *dev)
{
   struct d3d12_shader_cache_counts snapshot;
   struct d3d12_device *report_dev = NULL;
   struct d3d12_shader_cache_state *state;

   if (dev == NULL)
      return;
   memset(&snapshot, 0, sizeof(snapshot));
   AcquireSRWLockExclusive(&d3d12_shader_cache_lock);
   state = d3d12_shader_cache_find_locked(dev);
   if (state != NULL) {
      report_dev = state->device;
      d3d12_shader_cache_read_counts_locked(state, &snapshot);
      d3d12_shader_cache_clear_state_locked(state);
   }
   ReleaseSRWLockExclusive(&d3d12_shader_cache_lock);
   if (report_dev != NULL)
      d3d12_shader_cache_report_snapshot(report_dev, &snapshot);
}

int32_t
d3d12_shader_cache_live_items_for_test(void)
{
   return p_atomic_read(&d3d12_shader_cache_live_allocs);
}
