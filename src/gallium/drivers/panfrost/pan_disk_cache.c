/*
 * Copyright (c) 2022 Amazon.com, Inc. or its affiliates.
 * Copyright © 2018 Intel Corporation
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
/* 驱动标识取模块文件的最后写入时间（util/disk_cache_os.c 的
 * disk_cache_get_function_identifier），失败时写一行 GetLastError 的取值。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "compiler/nir/nir.h"
#include "util/blob.h"
#include "util/build_id.h"
#include "util/disk_cache.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/mesa-sha1.h"
#include "util/simple_mtx.h"

#include "git_sha1.h" /* MESA_GIT_SHA1：运行时缓存版本串的构建标识 */
#include "pan_context.h"
#include "pan_public.h" /* panfrost_screen_open_disk_cache */

#ifdef ENABLE_SHADER_CACHE
static bool debug = false;
#endif

#if defined(_WIN32) && defined(ENABLE_SHADER_CACHE)
/* 取不到模块标识的原因行只写第一次，之后只递增计数：同一进程里每个 D3D9 设备建屏
 * 都会尝试打开缓存，同一原因重复写满日志没有用处。 */
static unsigned identifier_failure_count;
/* disk_cache_create 回空的原因行同样只写第一次。 */
static unsigned create_failure_count;
#endif

extern int midgard_debug;
extern int bifrost_debug;

/* 运行时缓存的版本串。盘上缓存用 build id 与驱动标志区分版本（见
 * panfrost_disk_cache_init），运行时缓存没有这两项，改用这个字符串。
 * 构建标识取提交号 MESA_GIT_SHA1；构建时取不到提交号（空串）时取驱动 UUID 的
 * 十六进制，与 OpenCL 报的驱动 UUID 同一份（panfrost_get_driver_uuid）。 */
static void
panfrost_shader_cache_version(const struct panfrost_screen *screen, char *out,
                              size_t size)
{
   uint64_t driver_flags = screen->dev.debug;
   driver_flags |= ((uint64_t)(midgard_debug | bifrost_debug) << 32);

   char build[2 * PIPE_UUID_SIZE + 1];
   if (MESA_GIT_SHA1[0] != '\0') {
      snprintf(build, sizeof build, "%s", MESA_GIT_SHA1);
   } else {
      uint8_t uuid[PIPE_UUID_SIZE];
      struct pipe_screen *pscreen = (struct pipe_screen *)&screen->base;

      pscreen->get_driver_uuid(pscreen, (char *)uuid);
      for (unsigned i = 0; i < PIPE_UUID_SIZE; i++)
         snprintf(build + 2 * i, 3, "%02x", uuid[i]);
   }

   panfrost_shader_cache_version_string(build,
                                        panfrost_device_gpu_id(&screen->dev),
                                        driver_flags, out, size);
}

/* 运行时缓存的键：编译器版本串、着色器的 NIR 哈希与变体键，内容与
 * panfrost_disk_cache_compute_key 相同（nir_sha1 与 shader_key），只是把盘上
 * 缓存的驱动键换成上面的版本串。 */
static void
panfrost_shader_cache_key_for(const struct panfrost_screen *screen,
                              const struct panfrost_uncompiled_shader *uncompiled,
                              const struct panfrost_shader_key *shader_key,
                              uint8_t key[SHA1_DIGEST_LENGTH])
{
   char version[PANFROST_SHADER_CACHE_VERSION_SIZE];

   panfrost_shader_cache_version(screen, version, sizeof version);
   panfrost_shader_cache_compute_key(version, uncompiled->nir_sha1, shader_key,
                                     sizeof(*shader_key), key);
}

void
panfrost_shader_cache_serialize(const struct panfrost_shader_binary *binary,
                                struct blob *blob)
{
   const struct panfrost_shader_cache_value value = {
      .binary = binary->binary.data,
      .binary_size = binary->binary.size,
      .info = &binary->info,
      .info_size = sizeof(binary->info),
      .sysvals = &binary->sysvals,
      .sysvals_size = sizeof(binary->sysvals),
      .constant_data = &binary->constant_data,
      .constant_data_size = sizeof(binary->constant_data),
   };

   panfrost_shader_cache_value_write(blob, &value);
}

bool
panfrost_shader_cache_deserialize(const void *data, size_t size,
                                  struct panfrost_shader_binary *binary)
{
   struct panfrost_shader_cache_value value = {
      .info_size = sizeof(binary->info),
      .sysvals_size = sizeof(binary->sysvals),
      .constant_data_size = sizeof(binary->constant_data),
   };

   /* 先按长度核对四段，长度不够时 value_read 返回 false；全部通过再分配与拷贝，
    * 长度不够的值不会动 binary。 */
   if (!panfrost_shader_cache_value_read(data, size, &value))
      return false;

   binary->binary = UTIL_DYNARRAY_INIT;
   if (value.binary_size > 0) {
      void *ptr = util_dynarray_resize_bytes(&binary->binary, value.binary_size, 1);
      memcpy(ptr, value.binary, value.binary_size);
   }
   memcpy(&binary->info, value.info, sizeof(binary->info));
   memcpy(&binary->sysvals, value.sysvals, sizeof(binary->sysvals));
   memcpy(&binary->constant_data, value.constant_data,
          sizeof(binary->constant_data));

   return true;
}

#ifdef ENABLE_SHADER_CACHE
/**
 * Compute a disk cache key for the given uncompiled shader and shader key.
 */
static void
panfrost_disk_cache_compute_key(
   struct disk_cache *cache,
   const struct panfrost_uncompiled_shader *uncompiled,
   const struct panfrost_shader_key *shader_key, cache_key cache_key)
{
   uint8_t data[sizeof(uncompiled->nir_sha1) + sizeof(*shader_key)];

   memcpy(data, uncompiled->nir_sha1, sizeof(uncompiled->nir_sha1));
   memcpy(data + sizeof(uncompiled->nir_sha1), shader_key, sizeof(*shader_key));

   disk_cache_compute_key(cache, data, sizeof(data), cache_key);
}
#endif

/**
 * Store the given compiled shader in the disk cache.
 *
 * This should only be called on newly compiled shaders.  No checking is
 * done to prevent repeated stores of the same shader.
 */
void
panfrost_disk_cache_store(struct disk_cache *cache,
                          const struct panfrost_uncompiled_shader *uncompiled,
                          const struct panfrost_shader_key *key,
                          const struct panfrost_shader_binary *binary)
{
#ifdef ENABLE_SHADER_CACHE
   if (!cache)
      return;

   MESA_TRACE_FUNC();

   cache_key cache_key;
   panfrost_disk_cache_compute_key(cache, uncompiled, key, cache_key);

   if (debug) {
      char sha1[SHA1_DIGEST_STRING_LENGTH];
      _mesa_sha1_format(sha1, cache_key);
      fprintf(stderr, "[mesa disk cache] storing %s\n", sha1);
   }

   struct blob blob;
   blob_init(&blob);

   panfrost_shader_cache_serialize(binary, &blob);

   disk_cache_put(cache, cache_key, blob.data, blob.size, NULL);
   blob_finish(&blob);
#endif
}

/**
 * Search for a compiled shader in the disk cache.
 */
bool
panfrost_disk_cache_retrieve(struct disk_cache *cache,
                             const struct panfrost_uncompiled_shader *uncompiled,
                             const struct panfrost_shader_key *key,
                             struct panfrost_shader_binary *binary)
{
#ifdef ENABLE_SHADER_CACHE
   if (!cache)
      return false;

   MESA_TRACE_FUNC();

   cache_key cache_key;
   panfrost_disk_cache_compute_key(cache, uncompiled, key, cache_key);

   if (debug) {
      char sha1[SHA1_DIGEST_STRING_LENGTH];
      _mesa_sha1_format(sha1, cache_key);
      fprintf(stderr, "[mesa disk cache] retrieving %s: ", sha1);
   }

   size_t size;
   void *buffer = disk_cache_get(cache, cache_key, &size);

   if (debug)
      fprintf(stderr, "%s\n", buffer ? "found" : "missing");

   if (!buffer)
      return false;

   bool ok = panfrost_shader_cache_deserialize(buffer, size, binary);

   free(buffer);

   return ok;
#else
   return false;
#endif
}

/* 运行时着色器缓存的私有钩子，每个屏一项。
 *
 * D3D10/11 用户态驱动每个设备建一个屏（d3d10umd 的 d3d10_create_device_screen），
 * 同一进程可以有多个屏；每个设备在自己的屏上设、清钩子。struct panfrost_screen
 * 不带这几个字段，钩子按屏登记在本文件的表里（pan_shader_cache.h 的
 * panfrost_shader_cache_slot，键是屏指针），设一个屏不影响别的屏，清除只摘下
 * 本屏的项。屏销毁时 pan_screen.c 清本屏的钩子，项随之释放，下一个屏复用同一
 * 地址时不会沿用旧钩子。
 *
 * 加锁：rt_cache_lock 保护表本身（查找、挂上、摘下）；每项另有一把锁，取值与
 * 存值回调在持本项的锁期间执行，钩子的设置与清除也持这把锁。钩子里的 context
 * 是设备，清除钩子之后设备可以销毁：清除时摘下项、再等本项的锁，正在进行的
 * 回调结束之后才释放，此后不会再有回调拿到这个 context。锁序固定为先表后项；
 * 回调执行期间只持项的锁，同一屏上的取值与存值因此串行，不同屏互不等待。 */
struct rt_cache_screen {
   struct panfrost_shader_cache_slot slot;
   simple_mtx_t lock;
};

static simple_mtx_t rt_cache_lock = SIMPLE_MTX_INITIALIZER;
static struct panfrost_shader_cache_slot *rt_cache_slots;

static struct rt_cache_screen *
rt_cache_screen_of(struct panfrost_shader_cache_slot *slot)
{
   return container_of(slot, struct rt_cache_screen, slot);
}

void
panfrost_screen_set_shader_cache_hooks(
   struct pipe_screen *pscreen, void *context,
   bool (*get)(void *context, const uint8_t *key, size_t key_len, void **data,
               size_t *size),
   bool (*put)(void *context, const uint8_t *key, size_t key_len,
               const void *data, size_t size))
{
   const bool clear = context == NULL || get == NULL || put == NULL;

   simple_mtx_lock(&rt_cache_lock);
   struct panfrost_shader_cache_slot **where =
      panfrost_shader_cache_slot_find(&rt_cache_slots, pscreen);

   if (clear) {
      if (where) {
         struct rt_cache_screen *s =
            rt_cache_screen_of(panfrost_shader_cache_slot_unlink(where));

         /* 摘下之后没有新的回调能找到这一项；等正在进行的回调结束再释放。 */
         simple_mtx_lock(&s->lock);
         simple_mtx_unlock(&s->lock);
         simple_mtx_destroy(&s->lock);
         free(s);
      }
   } else if (where) {
      struct rt_cache_screen *s = rt_cache_screen_of(*where);

      simple_mtx_lock(&s->lock);
      s->slot.hooks.context = context;
      s->slot.hooks.get = get;
      s->slot.hooks.put = put;
      simple_mtx_unlock(&s->lock);
   } else {
      struct rt_cache_screen *s = calloc(1, sizeof(*s));

      if (s == NULL) {
         mesa_logw("panfrost: runtime shader cache hooks for screen %p not "
                   "set: out of memory for a %zu byte entry; shaders on this "
                   "screen are not cached",
                   (void *)pscreen, sizeof(*s));
      } else {
         simple_mtx_init(&s->lock, mtx_plain);
         s->slot.screen = pscreen;
         s->slot.hooks.context = context;
         s->slot.hooks.get = get;
         s->slot.hooks.put = put;
         panfrost_shader_cache_slot_insert(&rt_cache_slots, &s->slot);
      }
   }
   simple_mtx_unlock(&rt_cache_lock);
}

/* 找本屏的项并持它的锁返回；本屏没有钩子时返回 NULL。调用方用完钩子后解锁。 */
static struct rt_cache_screen *
rt_cache_acquire(struct pipe_screen *pscreen)
{
   struct rt_cache_screen *s = NULL;

   simple_mtx_lock(&rt_cache_lock);
   struct panfrost_shader_cache_slot **where =
      panfrost_shader_cache_slot_find(&rt_cache_slots, pscreen);
   if (where) {
      s = rt_cache_screen_of(*where);
      simple_mtx_lock(&s->lock);
   }
   simple_mtx_unlock(&rt_cache_lock);
   return s;
}

/* 本屏钩子的一份拷贝（诊断用）。拷贝里的 context 只在本屏的钩子被清除之前
 * 有效；取值与存值不经这里，经 rt_cache_acquire 在持锁期间调用回调。 */
bool
panfrost_screen_get_shader_cache_hooks(
   struct pipe_screen *pscreen, struct panfrost_shader_cache_hooks *out)
{
   struct rt_cache_screen *s = pscreen ? rt_cache_acquire(pscreen) : NULL;

   if (s == NULL)
      return false;

   *out = s->slot.hooks;
   simple_mtx_unlock(&s->lock);
   return true;
}

void
panfrost_shader_cache_store(struct pipe_screen *pscreen,
                            const struct panfrost_uncompiled_shader *uncompiled,
                            const struct panfrost_shader_key *key,
                            const struct panfrost_shader_binary *binary)
{
   struct panfrost_screen *screen = pan_screen(pscreen);
   struct rt_cache_screen *s = rt_cache_acquire(pscreen);

   if (s == NULL) {
      panfrost_disk_cache_store(screen->disk_cache, uncompiled, key, binary);
      return;
   }

   uint8_t cache_key[SHA1_DIGEST_LENGTH];
   panfrost_shader_cache_key_for(screen, uncompiled, key, cache_key);

   struct blob blob;
   blob_init(&blob);
   panfrost_shader_cache_serialize(binary, &blob);
   panfrost_shader_cache_put(&s->slot.hooks, cache_key, blob.data, blob.size);
   simple_mtx_unlock(&s->lock);
   blob_finish(&blob);
}

bool
panfrost_shader_cache_retrieve(struct pipe_screen *pscreen,
                               const struct panfrost_uncompiled_shader *uncompiled,
                               const struct panfrost_shader_key *key,
                               struct panfrost_shader_binary *binary)
{
   struct panfrost_screen *screen = pan_screen(pscreen);
   struct rt_cache_screen *s = rt_cache_acquire(pscreen);

   if (s == NULL)
      return panfrost_disk_cache_retrieve(screen->disk_cache, uncompiled, key,
                                          binary);

   uint8_t cache_key[SHA1_DIGEST_LENGTH];
   panfrost_shader_cache_key_for(screen, uncompiled, key, cache_key);

   void *data = NULL;
   size_t size = 0;
   const bool hit =
      panfrost_shader_cache_get(&s->slot.hooks, cache_key, &data, &size);
   simple_mtx_unlock(&s->lock);
   if (!hit)
      return false;

   bool ok = panfrost_shader_cache_deserialize(data, size, binary);

   free(data);

   return ok;
}

/* 建本屏的盘上缓存并返回；不建（构建没有开 shader-cache）或无法创建时返回 NULL。
 * 不写 screen->disk_cache，由调用方写。 */
static struct disk_cache *
panfrost_disk_cache_create(struct panfrost_screen *screen)
{
#ifdef ENABLE_SHADER_CACHE
   const char *renderer = screen->base.get_name(&screen->base);

#ifdef _WIN32
   /* Windows 的 PE 文件没有 ELF build-id。驱动标识改由版本号与
    * panfrost_disk_cache_init 所在模块文件的最后写入时间组成，换驱动包后旧条目
    * 一律不命中。取不到模块标识时不打开缓存，着色器仍然编译。 */
   struct mesa_sha1 identifier_ctx;
   uint8_t identifier[SHA1_DIGEST_LENGTH];
   unsigned long win_error = 0;

   _mesa_sha1_init(&identifier_ctx);
   if (!disk_cache_get_function_identifier(panfrost_disk_cache_init,
                                           &identifier_ctx)) {
      win_error = GetLastError();
      if (identifier_failure_count++ == 0) {
         mesa_logw("panfrost: disk cache not opened for screen %p: the last write "
                   "time of the module that contains panfrost_disk_cache_init is "
                   "unavailable (GetLastError = %lu); shaders on this screen are "
                   "not cached",
                   (void *)screen, win_error);
      }
      return NULL;
   }
   _mesa_sha1_final(&identifier_ctx, identifier);

   char timestamp[SHA1_DIGEST_STRING_LENGTH];
   panfrost_shader_cache_driver_key(PACKAGE_VERSION, identifier, timestamp);

   /* Consider any flags affecting the compile when caching */
   uint64_t driver_flags = screen->dev.debug;
   driver_flags |= ((uint64_t)(midgard_debug | bifrost_debug) << 32);

   struct disk_cache *cache = disk_cache_create(renderer, timestamp, driver_flags);
   if (cache == NULL && create_failure_count++ == 0) {
      /* disk_cache_create 只在分配失败或写队列的线程无法启动时回空；目录、索引与
       * 加锁的失败由 Windows 一层自己写原因，返回的缓存类型为 DISK_CACHE_NONE。 */
      mesa_logw("panfrost: disk cache not opened for screen %p: disk_cache_create "
                "(renderer \"%s\") returned NULL (out of memory, or the write "
                "queue thread did not start); shaders on this screen are not "
                "cached",
                (void *)screen, renderer);
   }
   return cache;
#else
   const struct build_id_note *note =
      build_id_find_nhdr_for_addr(panfrost_disk_cache_init);
   assert(note && build_id_length(note) == BUILD_ID_EXPECTED_HASH_LENGTH); /* sha1 */

   const uint8_t *id_sha1 = build_id_data(note);
   assert(id_sha1);

   char timestamp[SHA1_DIGEST_STRING_LENGTH];
   _mesa_sha1_format(timestamp, id_sha1);

   /* Consider any flags affecting the compile when caching */
   uint64_t driver_flags = screen->dev.debug;
   driver_flags |= ((uint64_t)(midgard_debug | bifrost_debug) << 32);

   return disk_cache_create(renderer, timestamp, driver_flags);
#endif
#else
   (void)screen;
   return NULL;
#endif
}

/**
 * Initialize the on-disk shader cache.
 */
void
panfrost_disk_cache_init(struct panfrost_screen *screen)
{
   screen->disk_cache = panfrost_disk_cache_create(screen);
}

/* 打开盘上缓存，已打开时不重复打开。Windows 上建屏不打开缓存，由没有运行时
 * 着色器缓存接口的前端在建好屏之后、调试包装之前调这里：D3D9 是 d3d10umd
 * target 的 d3d10_panfrost_create_device_screen（D3D9Adapter.cpp 的 CreateDevice
 * 传 open_disk_cache = true），OpenCL 是 pipe-loader 的 WDDM 后端（pipe_loader_wddm.c 的
 * wddm_create_screen，只有 rusticl 用这个后端）。两者都是每建一个屏调一次、
 * 调用时屏还没有交给其它线程（D3D9 每个设备建自己的屏，rusticl 每个进程只建
 * 一次屏），因此这里不加锁。D3D10/11 的建设备走运行时会话的钩子，不调这里。
 * 非 Windows 建屏时已打开，这里不再打开。pscreen 必须是 panfrost 屏本身，不能是
 * debug_screen_wrap 包过的屏。打不开时缓存仍为空，原因由
 * panfrost_disk_cache_create 写一次。 */
void
panfrost_screen_open_disk_cache(struct pipe_screen *pscreen)
{
   struct panfrost_screen *screen = pan_screen(pscreen);

   if (screen->disk_cache != NULL)
      return;

   screen->disk_cache = panfrost_disk_cache_create(screen);
}
