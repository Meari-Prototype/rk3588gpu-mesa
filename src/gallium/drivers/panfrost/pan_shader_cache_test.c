/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 运行时着色器缓存的纯逻辑（pan_shader_cache.h）的单测：键、值的序列化、
 * 钩子分发与盘上缓存的驱动标识串。
 *
 * 覆盖：
 *   - 键：编译器版本串、NIR 哈希、变体键三项，内容与独立计算的 SHA1 相同；
 *     任一项变了键都变。
 *   - 盘上缓存的驱动标识串：版本号与模块标识的摘要，两个输入各变一次都变；
 *     在 Windows 上对测试程序自己的 main 取模块标识，两次取得的摘要相同。
 *   - 值：程序二进制、着色器信息、系统值三段往返逐字节相同；空二进制同样
 *     往返；值的长度不够（每一段截断）与长度字段越界都回 false。
 *   - 钩子：命中、不命中、取值回调回错、存值回调回错、钩子为空（等于现状：
 *     不缓存）；命中的值被截短时按不命中处理。
 *   - 按屏登记：两个屏各一项、经一个屏的钩子存值不进另一个屏、清除只摘下
 *     本屏、同一地址再登记是新项、摘表尾与表头。
 *
 * 真实输入：GPU 号 0xa8670005 是开发板实测值（rk3588gpu-win/docs/d3d-umd/loading/
 * device-creation/platform.md:35），版本串与键都按它算；NIR 哈希取 20 字节的
 * SHA1 形态，变体键用 16 字节的设想值，纯函数按传入长度算。键的算法与
 * panfrost_disk_cache_compute_key 相同（NIR 哈希 + 变体键），另加版本串。模块
 * 标识取测试程序自己的模块文件（main 的地址），不写死时间。
 * 文档：D11-OPT-CACHE
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pan_shader_cache.h"
#include "util/disk_cache.h"

static int failures;

/* main 的定义在文件末尾；模块标识一节的真实输入取 main 的地址。 */
int main(void);

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 开发板实测的 GPU 号（rk3588gpu-win/docs/d3d11/feature-level/formats/README.md） */
#define TEST_GPU_ID 0xa8670005u

/* 构建标识的两种取值：git_sha1_gen.py 写出的提交号形态，与取不到提交号时的
 * 驱动 UUID 十六进制（32 位） */
#define TEST_BUILD " (git-5b61685e85)"
#define TEST_BUILD_UUID "000102030405060708090a0b0c0d0e0f"

static void
test_version(void)
{
   char version[PANFROST_SHADER_CACHE_VERSION_SIZE];
   char other[PANFROST_SHADER_CACHE_VERSION_SIZE];

   panfrost_shader_cache_version_string(TEST_BUILD, TEST_GPU_ID, 0, version,
                                        sizeof version);
   CHECK(strstr(version, "gpu=a8670005") != NULL,
         "the version string must carry the board's GPU id: %s", version);
   CHECK(strstr(version, "flags=0000000000000000") != NULL,
         "the version string must carry the driver flags: %s", version);
   CHECK(strstr(version, "panfrost-shader-cache-2/") == version,
         "the version string must start with the format version: %s", version);

   panfrost_shader_cache_version_string(TEST_BUILD, TEST_GPU_ID + 1, 0, other,
                                        sizeof other);
   CHECK(strcmp(version, other) != 0,
         "a different GPU id must give a different version string");

   CHECK(strstr(version, "build=" TEST_BUILD " ") != NULL,
         "the version string must carry the build identity: %s", version);
   panfrost_shader_cache_version_string(" (git-5b61685e86)", TEST_GPU_ID, 0,
                                        other, sizeof other);
   CHECK(strcmp(version, other) != 0,
         "a different build must give a different version string");

   /* 最长的构建标识与全 1 的调试位也不截断：串以调试位结尾 */
   panfrost_shader_cache_version_string(TEST_BUILD_UUID, 0xffffffffu, UINT64_MAX,
                                        other, sizeof other);
   CHECK(strstr(other, "build=" TEST_BUILD_UUID " gpu=ffffffff "
                       "flags=ffffffffffffffff") != NULL,
         "the longest version string must fit the buffer: %s", other);
}

static void
test_key(void)
{
   uint8_t nir_sha1[SHA1_DIGEST_LENGTH];
   uint8_t key_a[SHA1_DIGEST_LENGTH];
   uint8_t key_b[SHA1_DIGEST_LENGTH];
   uint8_t expected[SHA1_DIGEST_LENGTH];
   uint8_t shader_key[16];
   char version[PANFROST_SHADER_CACHE_VERSION_SIZE];

   /* 版本串按开发板实测的 GPU 号算 */
   panfrost_shader_cache_version_string(TEST_BUILD, TEST_GPU_ID, 0, version,
                                        sizeof version);

   for (unsigned i = 0; i < sizeof(nir_sha1); i++)
      nir_sha1[i] = (uint8_t)(0x40 + i);
   for (unsigned i = 0; i < sizeof(shader_key); i++)
      shader_key[i] = (uint8_t)(0x10 + i);

   panfrost_shader_cache_compute_key(version, nir_sha1, shader_key,
                                     sizeof(shader_key), key_a);
   panfrost_shader_cache_compute_key(version, nir_sha1, shader_key,
                                     sizeof(shader_key), key_b);
   CHECK(memcmp(key_a, key_b, sizeof(key_a)) == 0,
         "the same inputs must give the same key");

   /* 独立算一遍：版本串、NIR 哈希、变体键依次进 SHA1 */
   struct mesa_sha1 ctx;
   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, version, strlen(version));
   _mesa_sha1_update(&ctx, nir_sha1, sizeof(nir_sha1));
   _mesa_sha1_update(&ctx, shader_key, sizeof(shader_key));
   _mesa_sha1_final(&ctx, expected);
   CHECK(memcmp(key_a, expected, sizeof(key_a)) == 0,
         "the key must be SHA1(version || nir_sha1 || shader_key)");

   /* 三项各变一次，键都要变 */
   panfrost_shader_cache_version_string(TEST_BUILD, TEST_GPU_ID + 1, 0,
                                        version, sizeof version);
   panfrost_shader_cache_compute_key(version, nir_sha1, shader_key,
                                     sizeof(shader_key), key_b);
   CHECK(memcmp(key_a, key_b, sizeof(key_a)) != 0,
         "a different version string must change the key");
   panfrost_shader_cache_version_string(TEST_BUILD, TEST_GPU_ID, 0, version,
                                        sizeof version);

   nir_sha1[0] ^= 0x01;
   panfrost_shader_cache_compute_key(version, nir_sha1, shader_key,
                                     sizeof(shader_key), key_b);
   CHECK(memcmp(key_a, key_b, sizeof(key_a)) != 0,
         "a different NIR hash must change the key");
   nir_sha1[0] ^= 0x01;

   shader_key[0] ^= 0x01;
   panfrost_shader_cache_compute_key(version, nir_sha1, shader_key,
                                     sizeof(shader_key), key_b);
   CHECK(memcmp(key_a, key_b, sizeof(key_a)) != 0,
         "a different variant key must change the key");
}

#define TEST_INFO_SIZE 24
#define TEST_SYSVALS_SIZE 40
#define TEST_CONSTANT_DATA_SIZE 8

/* 盘上缓存的驱动标识串：版本号与模块标识的摘要，两个输入各变一次时串都变；长度
 * 是 SHA1_DIGEST_STRING_LENGTH - 1（本树的摘要是 BLAKE3，32 字节）。 */
static void
test_driver_key(void)
{
   uint8_t identifier[SHA1_DIGEST_LENGTH];
   char key_a[SHA1_DIGEST_STRING_LENGTH];
   char key_b[SHA1_DIGEST_STRING_LENGTH];

   for (unsigned i = 0; i < sizeof(identifier); i++)
      identifier[i] = (uint8_t)(0x30 + i);

   panfrost_shader_cache_driver_key("26.0.8", identifier, key_a);
   panfrost_shader_cache_driver_key("26.0.8", identifier, key_b);
   CHECK(strcmp(key_a, key_b) == 0,
         "the same version and identifier must give the same driver key");
   CHECK(strlen(key_a) == SHA1_DIGEST_STRING_LENGTH - 1,
         "the driver key must be %d hexadecimal characters (got %zu)",
         SHA1_DIGEST_STRING_LENGTH - 1, strlen(key_a));

   identifier[SHA1_DIGEST_LENGTH - 1] ^= 0x01;
   panfrost_shader_cache_driver_key("26.0.8", identifier, key_b);
   CHECK(strcmp(key_a, key_b) != 0,
         "a different module identifier must change the driver key");
   identifier[SHA1_DIGEST_LENGTH - 1] ^= 0x01;

   panfrost_shader_cache_driver_key("26.0.9", identifier, key_b);
   CHECK(strcmp(key_a, key_b) != 0,
         "a different version must change the driver key");
}

#ifdef _WIN32
/* 真实输入：模块标识对测试程序自己的 main 取（驱动在 Windows 上取函数所在模块
 * 文件的最后写入时间）。取不到时按失败计，不换测试自己做一份。 */
static void
test_function_identifier(void)
{
   struct mesa_sha1 ctx_a, ctx_b;
   uint8_t identifier_a[SHA1_DIGEST_LENGTH];
   uint8_t identifier_b[SHA1_DIGEST_LENGTH];

   _mesa_sha1_init(&ctx_a);
   const bool ok_a = disk_cache_get_function_identifier((void *)main, &ctx_a);
   _mesa_sha1_final(&ctx_a, identifier_a);

   _mesa_sha1_init(&ctx_b);
   const bool ok_b = disk_cache_get_function_identifier((void *)main, &ctx_b);
   _mesa_sha1_final(&ctx_b, identifier_b);

   CHECK(ok_a, "the module identity of main must be available");
   CHECK(ok_b, "the module identity of main must be available the second time");
   CHECK(memcmp(identifier_a, identifier_b, sizeof(identifier_a)) == 0,
         "the same module must give the same identity twice");
}
#endif

static void
fill_value(struct panfrost_shader_cache_value *value, uint8_t seed,
           unsigned binary_size, uint8_t *binary, uint8_t *info,
           uint8_t *sysvals, uint8_t *constant_data)
{
   for (unsigned i = 0; i < binary_size; i++)
      binary[i] = (uint8_t)(seed + i);
   for (unsigned i = 0; i < TEST_INFO_SIZE; i++)
      info[i] = (uint8_t)(seed + 0x20 + i);
   for (unsigned i = 0; i < TEST_SYSVALS_SIZE; i++)
      sysvals[i] = (uint8_t)(seed + 0x40 + i);
   for (unsigned i = 0; i < TEST_CONSTANT_DATA_SIZE; i++)
      constant_data[i] = (uint8_t)(seed + 0x60 + i);

   value->binary = binary;
   value->binary_size = binary_size;
   value->info = info;
   value->info_size = TEST_INFO_SIZE;
   value->sysvals = sysvals;
   value->sysvals_size = TEST_SYSVALS_SIZE;
   value->constant_data = constant_data;
   value->constant_data_size = TEST_CONSTANT_DATA_SIZE;
}

static bool
value_matches(const struct panfrost_shader_cache_value *a,
              const struct panfrost_shader_cache_value *b)
{
   if (a->binary_size != b->binary_size)
      return false;
   if (a->binary_size > 0 &&
       memcmp(a->binary, b->binary, a->binary_size) != 0)
      return false;
   return memcmp(a->info, b->info, a->info_size) == 0 &&
          memcmp(a->sysvals, b->sysvals, a->sysvals_size) == 0 &&
          memcmp(a->constant_data, b->constant_data,
                 a->constant_data_size) == 0;
}

static void
test_value(void)
{
   uint8_t binary[64];
   uint8_t info[TEST_INFO_SIZE];
   uint8_t sysvals[TEST_SYSVALS_SIZE];
   uint8_t constant_data[TEST_CONSTANT_DATA_SIZE];
   struct panfrost_shader_cache_value src;
   struct panfrost_shader_cache_value dst;
   struct blob blob;

   fill_value(&src, 0x11, 37, binary, info, sysvals, constant_data);

   blob_init(&blob);
   panfrost_shader_cache_value_write(&blob, &src);
   CHECK(blob.size == 4 + 37 + TEST_INFO_SIZE + TEST_SYSVALS_SIZE +
                         TEST_CONSTANT_DATA_SIZE,
         "the value must hold the size, the binary, the info, the sysvals and "
         "the constant data "
         "(got %zu bytes)", (size_t)blob.size);

   dst.info_size = TEST_INFO_SIZE;
   dst.sysvals_size = TEST_SYSVALS_SIZE;
   dst.constant_data_size = TEST_CONSTANT_DATA_SIZE;
   CHECK(panfrost_shader_cache_value_read(blob.data, blob.size, &dst),
         "a complete value must be read back");
   CHECK(value_matches(&src, &dst), "the value must round-trip");

   /* 值的长度不够：每一段截断都回 false */
   for (size_t len = 0; len < blob.size; len++) {
      dst.info_size = TEST_INFO_SIZE;
      dst.sysvals_size = TEST_SYSVALS_SIZE;
      dst.constant_data_size = TEST_CONSTANT_DATA_SIZE;
      CHECK(!panfrost_shader_cache_value_read(blob.data, len, &dst),
            "a value of %zu bytes (of %zu) must not be read back", len,
            (size_t)blob.size);
   }

   /* 长度字段越界：只有 4 字节的长度，值里没有那么多字节 */
   const uint8_t oversized[4] = {0xff, 0xff, 0xff, 0xff};
   dst.info_size = TEST_INFO_SIZE;
   dst.sysvals_size = TEST_SYSVALS_SIZE;
   dst.constant_data_size = TEST_CONSTANT_DATA_SIZE;
   CHECK(!panfrost_shader_cache_value_read(oversized, sizeof(oversized), &dst),
         "an oversized binary length must not be read back");

   /* 空二进制同样往返 */
   fill_value(&src, 0x22, 0, binary, info, sysvals, constant_data);
   blob_finish(&blob);
   blob_init(&blob);
   panfrost_shader_cache_value_write(&blob, &src);
   dst.info_size = TEST_INFO_SIZE;
   dst.sysvals_size = TEST_SYSVALS_SIZE;
   dst.constant_data_size = TEST_CONSTANT_DATA_SIZE;
   CHECK(panfrost_shader_cache_value_read(blob.data, blob.size, &dst),
         "an empty binary must be read back");
   CHECK(value_matches(&src, &dst), "an empty binary must round-trip");

   blob_finish(&blob);
}

/* 假的运行时缓存：一个键、一个值。get 与 put 可以分别设成回错。 */
struct fake_cache {
   uint8_t key[SHA1_DIGEST_LENGTH];
   uint8_t value[256];
   size_t value_size;
   bool have;
   bool get_error;
   bool put_error;
   unsigned gets;
   unsigned puts;
};

static bool
fake_get(void *context, const uint8_t *key, size_t key_len, void **data,
         size_t *size)
{
   struct fake_cache *cache = (struct fake_cache *)context;

   cache->gets++;

   if (cache->get_error || !cache->have || key_len != sizeof(cache->key) ||
       memcmp(key, cache->key, key_len) != 0)
      return false;

   void *copy = malloc(cache->value_size);
   if (copy == NULL)
      return false;

   memcpy(copy, cache->value, cache->value_size);
   *data = copy;
   *size = cache->value_size;
   return true;
}

static bool
fake_put(void *context, const uint8_t *key, size_t key_len, const void *data,
         size_t size)
{
   struct fake_cache *cache = (struct fake_cache *)context;

   cache->puts++;

   if (cache->put_error)
      return false;

   if (key_len != sizeof(cache->key) || size > sizeof(cache->value))
      return false;

   memcpy(cache->key, key, key_len);
   memcpy(cache->value, data, size);
   cache->value_size = size;
   cache->have = true;
   return true;
}

static void
test_hooks(void)
{
   uint8_t binary[64];
   uint8_t info[TEST_INFO_SIZE];
   uint8_t sysvals[TEST_SYSVALS_SIZE];
   uint8_t constant_data[TEST_CONSTANT_DATA_SIZE];
   struct panfrost_shader_cache_value src;
   struct panfrost_shader_cache_value dst;
   struct panfrost_shader_cache_hooks hooks;
   struct fake_cache cache = {0};
   uint8_t key[SHA1_DIGEST_LENGTH];
   struct blob blob;

   for (unsigned i = 0; i < sizeof(key); i++)
      key[i] = (uint8_t)(0x80 + i);

   fill_value(&src, 0x33, 48, binary, info, sysvals, constant_data);
   blob_init(&blob);
   panfrost_shader_cache_value_write(&blob, &src);

   /* 钩子为空：不缓存，与现状相同 */
   void *data = NULL;
   size_t size = 0;
   CHECK(!panfrost_shader_cache_get(NULL, key, &data, &size),
         "without hooks nothing is retrieved");
   CHECK(!panfrost_shader_cache_put(NULL, key, blob.data, blob.size),
         "without hooks nothing is stored");
   CHECK(cache.gets == 0 && cache.puts == 0,
         "without hooks the callbacks must not be called");

   hooks.context = &cache;
   hooks.get = fake_get;
   hooks.put = fake_put;

   /* 不命中 */
   CHECK(!panfrost_shader_cache_get(&hooks, key, &data, &size),
         "an empty cache must not hit");
   CHECK(cache.gets == 1, "the get callback must be called once (got %u)",
         cache.gets);

   /* 存值后命中 */
   CHECK(panfrost_shader_cache_put(&hooks, key, blob.data, blob.size),
         "the store callback must succeed");
   CHECK(cache.puts == 1 && cache.have,
         "the store callback must keep the value");

   data = NULL;
   size = 0;
   CHECK(panfrost_shader_cache_get(&hooks, key, &data, &size),
         "the stored value must hit");
   dst.info_size = TEST_INFO_SIZE;
   dst.sysvals_size = TEST_SYSVALS_SIZE;
   dst.constant_data_size = TEST_CONSTANT_DATA_SIZE;
   CHECK(panfrost_shader_cache_value_read(data, size, &dst),
         "the stored value must be readable");
   CHECK(value_matches(&src, &dst), "the stored value must round-trip");
   free(data);

   /* 变体键不同：不命中 */
   key[0] ^= 0x01;
   CHECK(!panfrost_shader_cache_get(&hooks, key, &data, &size),
         "a different key must not hit");
   key[0] ^= 0x01;

   /* 取值回调回错：按不命中处理 */
   cache.get_error = true;
   CHECK(!panfrost_shader_cache_get(&hooks, key, &data, &size),
         "a failing get callback must be a miss");
   cache.get_error = false;

   /* 存值回调回错：回 false，旧值不变 */
   const size_t value_size_before = cache.value_size;
   cache.put_error = true;
   CHECK(!panfrost_shader_cache_put(&hooks, key, blob.data, blob.size),
         "a failing store callback must be reported");
   CHECK(cache.value_size == value_size_before,
         "a failing store callback must leave the cache as it was");
   cache.put_error = false;

   /* 命中的值被截短：取值成功但读不回来，按不命中处理 */
   cache.value_size = blob.size - 1;
   data = NULL;
   size = 0;
   CHECK(panfrost_shader_cache_get(&hooks, key, &data, &size),
         "a truncated value is still a hit at the callback level");
   dst.info_size = TEST_INFO_SIZE;
   dst.sysvals_size = TEST_SYSVALS_SIZE;
   dst.constant_data_size = TEST_CONSTANT_DATA_SIZE;
   CHECK(!panfrost_shader_cache_value_read(data, size, &dst),
         "a truncated value must not be read back");
   free(data);

   blob_finish(&blob);
}

/* 钩子按屏登记：两个屏（同进程两个 D3D 设备各建一个屏）各一项，设一个屏不
 * 改另一个屏的钩子，清除只摘下本屏的项，摘下后同一地址再登记是新的一项。
 * 屏指针取两个局部变量的地址，登记表只作键比较、不解引用。 */
static void
test_slots(void)
{
   int screen_a_storage, screen_b_storage, screen_c_storage;
   const void *screen_a = &screen_a_storage;
   const void *screen_b = &screen_b_storage;
   const void *screen_c = &screen_c_storage;
   struct fake_cache cache_a = {0};
   struct fake_cache cache_b = {0};
   struct panfrost_shader_cache_slot slot_a = {0};
   struct panfrost_shader_cache_slot slot_b = {0};
   struct panfrost_shader_cache_slot slot_a2 = {0};
   struct panfrost_shader_cache_slot *head = NULL;

   /* 空表：哪个屏都找不到 */
   CHECK(panfrost_shader_cache_slot_find(&head, screen_a) == NULL,
         "an empty table must not have screen A");

   slot_a.screen = screen_a;
   slot_a.hooks.context = &cache_a;
   slot_a.hooks.get = fake_get;
   slot_a.hooks.put = fake_put;
   panfrost_shader_cache_slot_insert(&head, &slot_a);

   slot_b.screen = screen_b;
   slot_b.hooks.context = &cache_b;
   slot_b.hooks.get = fake_get;
   slot_b.hooks.put = fake_put;
   panfrost_shader_cache_slot_insert(&head, &slot_b);

   /* 两个屏各找到自己的项，context 是各自的设备 */
   struct panfrost_shader_cache_slot **wa =
      panfrost_shader_cache_slot_find(&head, screen_a);
   struct panfrost_shader_cache_slot **wb =
      panfrost_shader_cache_slot_find(&head, screen_b);
   CHECK(wa && *wa == &slot_a && (*wa)->hooks.context == &cache_a,
         "screen A must find its own hooks");
   CHECK(wb && *wb == &slot_b && (*wb)->hooks.context == &cache_b,
         "screen B must find its own hooks");
   CHECK(panfrost_shader_cache_slot_find(&head, screen_c) == NULL,
         "a screen without hooks must not find any entry");

   /* 经 A 的钩子存的值只进 A 的缓存 */
   uint8_t key[SHA1_DIGEST_LENGTH];
   for (unsigned i = 0; i < sizeof(key); i++)
      key[i] = (uint8_t)i;
   const uint8_t value[4] = {1, 2, 3, 4};
   CHECK(panfrost_shader_cache_put(&(*wa)->hooks, key, value, sizeof(value)),
         "storing through screen A must succeed");
   CHECK(cache_a.puts == 1 && cache_b.puts == 0,
         "screen A's store must not reach screen B (A %u, B %u)",
         cache_a.puts, cache_b.puts);

   /* 清除 A：只摘 A，B 照旧可找到 */
   struct panfrost_shader_cache_slot *gone =
      panfrost_shader_cache_slot_unlink(panfrost_shader_cache_slot_find(&head,
                                                                        screen_a));
   CHECK(gone == &slot_a && gone->next == NULL,
         "unlinking screen A must return A's entry");
   CHECK(panfrost_shader_cache_slot_find(&head, screen_a) == NULL,
         "screen A must be gone after the unlink");
   wb = panfrost_shader_cache_slot_find(&head, screen_b);
   CHECK(wb && *wb == &slot_b && (*wb)->hooks.context == &cache_b,
         "clearing screen A must keep screen B's hooks");

   /* 同一地址的屏再登记（屏销毁后地址被复用）：是新的一项 */
   slot_a2.screen = screen_a;
   slot_a2.hooks.context = &cache_b;
   slot_a2.hooks.get = fake_get;
   slot_a2.hooks.put = fake_put;
   panfrost_shader_cache_slot_insert(&head, &slot_a2);
   wa = panfrost_shader_cache_slot_find(&head, screen_a);
   CHECK(wa && *wa == &slot_a2, "a re-registered screen must find the new entry");

   /* 摘下表尾（B 在表头之后）再摘表头，表空 */
   panfrost_shader_cache_slot_unlink(panfrost_shader_cache_slot_find(&head,
                                                                     screen_b));
   CHECK(head == &slot_a2 && slot_a2.next == NULL,
         "unlinking the tail must leave only the head");
   panfrost_shader_cache_slot_unlink(panfrost_shader_cache_slot_find(&head,
                                                                     screen_a));
   CHECK(head == NULL, "the table must be empty after both unlinks");
}

int
main(void)
{
   test_version();
   test_key();
   test_driver_key();
#ifdef _WIN32
   test_function_identifier();
#endif
   test_value();
   test_hooks();
   test_slots();

   if (failures != 0) {
      printf("FAILED: %d check(s)\n", failures);
      return 1;
   }

   printf("OK\n");
   return 0;
}
