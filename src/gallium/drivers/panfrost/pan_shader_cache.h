/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D11-OPT-CACHE、UMC-CC-DISK

#ifndef PAN_SHADER_CACHE_H
#define PAN_SHADER_CACHE_H

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/blob.h"
#include "util/mesa-sha1.h"

/* 运行时着色器缓存（WDDM 2.2）的纯逻辑：键、值的序列化与钩子分发。与屏、NIR
 * 和编译器无关，主机单测（pan_shader_cache_test.c）直接调用。
 *
 * pan_disk_cache.c 把 struct panfrost_shader_binary 拆成这里的四个字节段，按屏
 * 存钩子（每屏一项，见下方 panfrost_shader_cache_slot），没有钩子时走盘上缓存
 * 那一支；pan_screen.c 在屏销毁时清本屏的钩子；d3d10umd 的 ShaderCache.cpp 在
 * 设置运行时会话时填本设备的屏的钩子。 */

/* 钩子。前端在把运行时的缓存会话设为当前会话时填，会话清空或屏销毁时清掉。
 * 钩子为空时不缓存，与没有运行时缓存之前的行为相同。
 *
 * key 是 20 字节的 SHA1（panfrost_shader_cache_compute_key）。get 命中时用
 * malloc 分配值，调用方用 free 释放；返回 false 表示没有这个键或运行时回调失败，
 * 两种都按不命中处理。 */
struct panfrost_shader_cache_hooks {
   void *context;
   bool (*get)(void *context, const uint8_t *key, size_t key_len, void **data,
               size_t *size);
   bool (*put)(void *context, const uint8_t *key, size_t key_len,
               const void *data, size_t size);
};

/* 值的四段：程序二进制、着色器信息、系统值、常量数据的位置。写进 blob 的顺序是
 * 长度、二进制、信息、系统值、常量数据的位置；前四项与上游盘上缓存的写法相同，
 * 常量数据的位置接在最后。 */
struct panfrost_shader_cache_value {
   const void *binary;
   uint32_t binary_size;
   const void *info;
   size_t info_size;
   const void *sysvals;
   size_t sysvals_size;
   const void *constant_data;
   size_t constant_data_size;
};

static inline void
panfrost_shader_cache_value_write(struct blob *blob,
                                  const struct panfrost_shader_cache_value *value)
{
   blob_write_uint32(blob, value->binary_size);
   blob_write_bytes(blob, value->binary, value->binary_size);
   blob_write_bytes(blob, value->info, value->info_size);
   blob_write_bytes(blob, value->sysvals, value->sysvals_size);
   blob_write_bytes(blob, value->constant_data, value->constant_data_size);
}

/* 从值的开头读回四段，指针指向 data 内部。调用方先填 info_size、sysvals_size 与
 * constant_data_size；值的长度不够、长度字段越界时返回 false，指针一个都不写。 */
static inline bool
panfrost_shader_cache_value_read(const void *data, size_t size,
                                 struct panfrost_shader_cache_value *value)
{
   struct blob_reader blob;

   blob_reader_init(&blob, data, size);

   uint32_t binary_size = blob_read_uint32(&blob);
   const void *binary = blob_read_bytes(&blob, binary_size);
   const void *info = blob_read_bytes(&blob, value->info_size);
   const void *sysvals = blob_read_bytes(&blob, value->sysvals_size);
   const void *constant_data =
      blob_read_bytes(&blob, value->constant_data_size);

   if (blob.overrun || binary == NULL || info == NULL || sysvals == NULL ||
       constant_data == NULL)
      return false;

   value->binary = binary;
   value->binary_size = binary_size;
   value->info = info;
   value->sysvals = sysvals;
   value->constant_data = constant_data;
   return true;
}

/* 版本串缓冲区的大小：格式版本、mesa 版本、构建标识（最长是 32 位十六进制的
 * 驱动 UUID）、GPU 号与调试位放得下。 */
#define PANFROST_SHADER_CACHE_VERSION_SIZE 160

/* 编译器版本串：格式版本、mesa 版本、构建标识、GPU 号与影响编译的调试位。任何
 * 一项变了，旧值都不再命中。盘上缓存用 build id 与驱动标志区分版本，运行时缓存
 * 没有 build id，改用这个串。build 是调用方给的构建标识（提交号，取不到时为
 * 驱动 UUID）：同一 mesa 版本号下换了编译器的驱动包，旧值也不再命中。 */
static inline void
panfrost_shader_cache_version_string(const char *build, uint32_t gpu_id,
                                     uint64_t driver_flags, char *out,
                                     size_t size)
{
   snprintf(out, size,
            "panfrost-shader-cache-2/%s build=%s gpu=%08x flags=%016" PRIx64,
            PACKAGE_VERSION, build, gpu_id, driver_flags);
}

/* 盘上缓存（gallium panfrost）的驱动标识串：版本号与模块标识的摘要，写成十六进制
 * （SHA1_DIGEST_STRING_LENGTH - 1 个字符）。Windows 的 PE 文件没有 ELF build-id，
 * 驱动标识改由模块文件的最后写入时间区分版本：同一版本的源码重新编译、驱动包换了
 * 模块文件之后，旧条目一律不命中。identifier 是 disk_cache_get_function_identifier
 * 对 panfrost_disk_cache_init 取得的摘要；取不到时调用方不打开缓存。 */
static inline void
panfrost_shader_cache_driver_key(const char *version,
                                 const uint8_t identifier[SHA1_DIGEST_LENGTH],
                                 char out[SHA1_DIGEST_STRING_LENGTH])
{
   struct mesa_sha1 ctx;
   uint8_t sha[SHA1_DIGEST_LENGTH];

   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, version, strlen(version));
   _mesa_sha1_update(&ctx, identifier, SHA1_DIGEST_LENGTH);
   _mesa_sha1_final(&ctx, sha);
   _mesa_sha1_format(out, sha);
}

/* 编译器版本串、NIR 哈希与变体键的 SHA1。 */
static inline void
panfrost_shader_cache_compute_key(const char *version,
                                  const uint8_t nir_sha1[SHA1_DIGEST_LENGTH],
                                  const void *shader_key, size_t shader_key_size,
                                  uint8_t key[SHA1_DIGEST_LENGTH])
{
   struct mesa_sha1 ctx;

   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, version, strlen(version));
   _mesa_sha1_update(&ctx, nir_sha1, SHA1_DIGEST_LENGTH);
   _mesa_sha1_update(&ctx, shader_key, shader_key_size);
   _mesa_sha1_final(&ctx, key);
}

/* 用钩子取值：钩子为空、没有这个键、回调回错都返回 false；命中时 *data 是
 * malloc 的缓冲区，调用方 free。 */
static inline bool
panfrost_shader_cache_get(const struct panfrost_shader_cache_hooks *hooks,
                          const uint8_t key[SHA1_DIGEST_LENGTH], void **data,
                          size_t *size)
{
   if (hooks == NULL || hooks->context == NULL || hooks->get == NULL)
      return false;

   return hooks->get(hooks->context, key, SHA1_DIGEST_LENGTH, data, size);
}

/* 用钩子存值：钩子为空或回调失败都返回 false，调用方仍然使用编译结果。 */
static inline bool
panfrost_shader_cache_put(const struct panfrost_shader_cache_hooks *hooks,
                          const uint8_t key[SHA1_DIGEST_LENGTH],
                          const void *data, size_t size)
{
   if (hooks == NULL || hooks->context == NULL || hooks->put == NULL)
      return false;

   return hooks->put(hooks->context, key, SHA1_DIGEST_LENGTH, data, size);
}

/* 钩子按屏登记：D3D10/11 用户态驱动每个设备建一个屏，同一进程可以有多个屏，
 * 每个屏的钩子是一项，彼此独立：设一个屏的钩子不影响别的屏，清除只摘下本屏
 * 的那一项。表是单链表，项的内存与加锁归调用方（pan_disk_cache.c）；这里只有
 * 查找、挂上与摘下三个操作，不分配、不加锁。screen 只作键比较，不解引用。 */
struct panfrost_shader_cache_slot {
   const void *screen;
   struct panfrost_shader_cache_hooks hooks;
   struct panfrost_shader_cache_slot *next;
};

/* 找 screen 的项：回指向该项的那个指针（表头或前一项的 next），便于摘下；
 * 没有这个屏时返回 NULL。 */
static inline struct panfrost_shader_cache_slot **
panfrost_shader_cache_slot_find(struct panfrost_shader_cache_slot **head,
                                const void *screen)
{
   for (struct panfrost_shader_cache_slot **p = head; *p; p = &(*p)->next) {
      if ((*p)->screen == screen)
         return p;
   }
   return NULL;
}

/* 把调用方分配并填好的项挂到表头。调用方先用 slot_find 确认表里没有同一个
 * 屏的项。 */
static inline void
panfrost_shader_cache_slot_insert(struct panfrost_shader_cache_slot **head,
                                  struct panfrost_shader_cache_slot *slot)
{
   slot->next = *head;
   *head = slot;
}

/* 摘下 where 指着的项（slot_find 的返回值），回这一项，内存由调用方释放。 */
static inline struct panfrost_shader_cache_slot *
panfrost_shader_cache_slot_unlink(struct panfrost_shader_cache_slot **where)
{
   struct panfrost_shader_cache_slot *slot = *where;

   *where = slot->next;
   slot->next = NULL;
   return slot;
}

#endif /* PAN_SHADER_CACHE_H */
