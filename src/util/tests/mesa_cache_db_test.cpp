/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * mesa_cache_db 的单测。
 *
 * 临时目录在测试的工作目录下，每个用例开始时删除重建。键长 CACHE_KEY_SIZE，
 * 各用例用 memset 填不同的字节。数据库的默认上限是 0，即每个条目都会触发淘汰，
 * 因此每个用例先用 mesa_cache_db_set_size_limit 设置上限。
 * 文档：UMC-CC-DISK
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "util/detect_os.h"
#include "util/disk_cache.h"
#include "util/mesa_cache_db.h"

#if DETECT_OS_WINDOWS
#include <windows.h>

#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>

#include "util/mesa_cache_db_win32.h"
#endif

static const char *const tmp_dir = "mesa-cache-db-test-tmp";

/* 1 GiB：不小于任何用例的写入量，也不会触发 Windows 上的分片上限下调。 */
static const uint64_t test_size_limit = 1073741824ull;

static std::string
tmp_path(const char *name)
{
   return std::string(tmp_dir) + "/" + name;
}

/* 删除上一次留下的临时目录再重建，保证每个用例从空数据库开始。 */
static void
reset_tmp_dir()
{
   std::error_code ec;

   std::filesystem::remove_all(tmp_dir, ec);
   ASSERT_TRUE(std::filesystem::create_directory(tmp_dir, ec))
      << "create " << tmp_dir << ": " << ec.message();
}

/* 生成从 first 开始逐字节递增的数据，用来核对读回的内容逐字节相同。 */
static std::vector<uint8_t>
make_blob(size_t size, uint8_t first)
{
   std::vector<uint8_t> blob(size);

   for (size_t i = 0; i < size; i++)
      blob[i] = (uint8_t)(first + i);

   return blob;
}

/* 把 id 放进键的前 4 个字节：数据库只按键的前 8 个字节算哈希。 */
static void
fill_key(uint8_t *key, uint32_t id)
{
   memset(key, 0x5a, CACHE_KEY_SIZE);
   memcpy(key, &id, sizeof(id));
}

static void
zero_db(struct mesa_cache_db *db)
{
   memset(db, 0, sizeof(*db));
}

TEST(MesaCacheDb, RoundTrip)
{
   reset_tmp_dir();

   uint8_t key[CACHE_KEY_SIZE];
   memset(key, 0x11, sizeof(key));
   const std::vector<uint8_t> blob = make_blob(4096, 0x11);

   struct mesa_cache_db db;
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, tmp_dir));
   mesa_cache_db_set_size_limit(&db, test_size_limit);
   ASSERT_TRUE(mesa_cache_db_entry_write(&db, key, blob.data(), blob.size()));
   mesa_cache_db_close(&db);

   struct mesa_cache_db read_db;
   zero_db(&read_db);
   ASSERT_TRUE(mesa_cache_db_open(&read_db, tmp_dir));

   size_t size = 0;
   void *data = mesa_cache_db_read_entry(&read_db, key, &size);
   ASSERT_NE(data, nullptr);
   EXPECT_EQ(blob.size(), size);
   EXPECT_EQ(0, memcmp(data, blob.data(), size));
   free(data);

   mesa_cache_db_close(&read_db);
}

TEST(MesaCacheDb, TwoHandles)
{
   reset_tmp_dir();

   struct mesa_cache_db a, b;
   zero_db(&a);
   zero_db(&b);
   ASSERT_TRUE(mesa_cache_db_open(&a, tmp_dir));
   ASSERT_TRUE(mesa_cache_db_open(&b, tmp_dir));
   mesa_cache_db_set_size_limit(&a, test_size_limit);
   mesa_cache_db_set_size_limit(&b, test_size_limit);

   uint8_t key[CACHE_KEY_SIZE];
   memset(key, 0x21, sizeof(key));
   const std::vector<uint8_t> blob_a = make_blob(256, 0x21);

   ASSERT_TRUE(mesa_cache_db_entry_write(&a, key, blob_a.data(),
                                         blob_a.size()));

   size_t size = 0;
   void *data = mesa_cache_db_read_entry(&b, key, &size);
   ASSERT_NE(data, nullptr);
   EXPECT_EQ(blob_a.size(), size);
   EXPECT_EQ(0, memcmp(data, blob_a.data(), size));
   free(data);

   memset(key, 0x22, sizeof(key));
   const std::vector<uint8_t> blob_b = make_blob(256, 0x22);

   ASSERT_TRUE(mesa_cache_db_entry_write(&b, key, blob_b.data(),
                                         blob_b.size()));

   data = mesa_cache_db_read_entry(&a, key, &size);
   ASSERT_NE(data, nullptr);
   EXPECT_EQ(blob_b.size(), size);
   EXPECT_EQ(0, memcmp(data, blob_b.data(), size));
   free(data);

   mesa_cache_db_close(&a);
   mesa_cache_db_close(&b);
}

/* 一个线程写 200 个键，写入完毕后由新句柄读回全部 400 个键。 */
static void
write_keys(const char *path, uint32_t base)
{
   struct mesa_cache_db db;
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, path));
   mesa_cache_db_set_size_limit(&db, test_size_limit);

   const std::vector<uint8_t> blob = make_blob(256, (uint8_t)base);

   for (uint32_t i = 0; i < 200; i++) {
      uint8_t key[CACHE_KEY_SIZE];
      fill_key(key, base + i);
      ASSERT_TRUE(mesa_cache_db_entry_write(&db, key, blob.data(),
                                            blob.size()));
   }

   mesa_cache_db_close(&db);
}

TEST(MesaCacheDb, Threads)
{
   reset_tmp_dir();

   const uint32_t base_a = 0x100;
   const uint32_t base_b = 0x200;

   std::thread thread_a(write_keys, tmp_dir, base_a);
   std::thread thread_b(write_keys, tmp_dir, base_b);
   thread_a.join();
   thread_b.join();

   struct mesa_cache_db db;
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, tmp_dir));

   for (uint32_t base : {base_a, base_b}) {
      const std::vector<uint8_t> blob = make_blob(256, (uint8_t)base);

      for (uint32_t i = 0; i < 200; i++) {
         uint8_t key[CACHE_KEY_SIZE];
         fill_key(key, base + i);

         size_t size = 0;
         void *data = mesa_cache_db_read_entry(&db, key, &size);
         ASSERT_NE(data, nullptr) << "base = " << base << ", i = " << i;
         EXPECT_EQ(blob.size(), size);
         EXPECT_EQ(0, memcmp(data, blob.data(), size));
         free(data);
      }
   }

   mesa_cache_db_close(&db);
}

TEST(MesaCacheDb, Eviction)
{
   reset_tmp_dir();

   struct mesa_cache_db db;
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, tmp_dir));
   mesa_cache_db_set_size_limit(&db, 65536);

   const std::vector<uint8_t> blob = make_blob(4096, 0x00);
   uint8_t first_key[CACHE_KEY_SIZE];
   uint8_t last_key[CACHE_KEY_SIZE];

   for (uint32_t i = 0; i < 40; i++) {
      uint8_t key[CACHE_KEY_SIZE];
      fill_key(key, 0x40 + i);

      if (i == 0)
         memcpy(first_key, key, sizeof(first_key));
      if (i == 39)
         memcpy(last_key, key, sizeof(last_key));

      ASSERT_TRUE(mesa_cache_db_entry_write(&db, key, blob.data(),
                                            blob.size()));
   }

   size_t size = 0;
   void *data = mesa_cache_db_read_entry(&db, last_key, &size);
   ASSERT_NE(data, nullptr);
   EXPECT_EQ(blob.size(), size);
   EXPECT_EQ(0, memcmp(data, blob.data(), size));
   free(data);

   data = mesa_cache_db_read_entry(&db, first_key, &size);
   EXPECT_EQ(data, nullptr);
   free(data);

   mesa_cache_db_close(&db);

   const uintmax_t file_size =
      std::filesystem::file_size(tmp_path("mesa_cache.db"));
   EXPECT_LE(file_size,
             (uintmax_t)(65536 + sizeof(struct mesa_db_file_header)));
}

TEST(MesaCacheDb, CorruptHeader)
{
   reset_tmp_dir();

   uint8_t key[CACHE_KEY_SIZE];
   memset(key, 0x33, sizeof(key));
   const std::vector<uint8_t> blob = make_blob(64, 0x33);

   struct mesa_cache_db db;
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, tmp_dir));
   mesa_cache_db_set_size_limit(&db, test_size_limit);
   ASSERT_TRUE(mesa_cache_db_entry_write(&db, key, blob.data(), blob.size()));
   mesa_cache_db_close(&db);

   /* 把缓存文件开头的 16 个字节写成 0xA5，文件头不再有效。 */
   FILE *file = fopen(tmp_path("mesa_cache.db").c_str(), "r+b");
   ASSERT_NE(file, nullptr);

   uint8_t junk[16];
   memset(junk, 0xa5, sizeof(junk));
   ASSERT_EQ(sizeof(junk), fwrite(junk, 1, sizeof(junk), file));
   fclose(file);

   /* 打开时重建两份文件，原来的键读不到；再写同一键后能读到。 */
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, tmp_dir));

   size_t size = 0;
   void *data = mesa_cache_db_read_entry(&db, key, &size);
   EXPECT_EQ(data, nullptr);
   free(data);

   ASSERT_TRUE(mesa_cache_db_entry_write(&db, key, blob.data(), blob.size()));

   data = mesa_cache_db_read_entry(&db, key, &size);
   ASSERT_NE(data, nullptr);
   EXPECT_EQ(blob.size(), size);
   EXPECT_EQ(0, memcmp(data, blob.data(), size));
   free(data);

   mesa_cache_db_close(&db);
}

#if DETECT_OS_WINDOWS
TEST(MesaCacheDb, UnicodePath)
{
   reset_tmp_dir();

   /* 目录名取「缓存」两字的 UTF-8 字节；宽字符名同样用转义写，
    * 不依赖源文件的字符集。 */
   const char *unicode_dir = "mesa-cache-db-test-tmp\\\xe7\xbc\x93\xe5\xad\x98";

   ASSERT_EQ(0, _wmkdir(L"mesa-cache-db-test-tmp\\\u7f13\u5b58"));

   uint8_t key[CACHE_KEY_SIZE];
   memset(key, 0x44, sizeof(key));
   const std::vector<uint8_t> blob = make_blob(4096, 0x44);

   struct mesa_cache_db db;
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, unicode_dir));
   mesa_cache_db_set_size_limit(&db, test_size_limit);
   ASSERT_TRUE(mesa_cache_db_entry_write(&db, key, blob.data(), blob.size()));
   mesa_cache_db_close(&db);

   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, unicode_dir));

   size_t size = 0;
   void *data = mesa_cache_db_read_entry(&db, key, &size);
   ASSERT_NE(data, nullptr);
   EXPECT_EQ(blob.size(), size);
   EXPECT_EQ(0, memcmp(data, blob.data(), size));
   free(data);

   mesa_cache_db_close(&db);

   struct _stat st;
   EXPECT_EQ(0, _wstat(L"mesa-cache-db-test-tmp\\\u7f13\u5b58", &st));
}

TEST(MesaCacheDb, AdvisoryLock)
{
   reset_tmp_dir();

   FILE *a = mesa_cache_db_win32_fopen(tmp_path("lock-file").c_str());
   ASSERT_NE(a, nullptr);
   FILE *b = mesa_cache_db_win32_fopen(tmp_path("lock-file").c_str());
   ASSERT_NE(b, nullptr);

   EXPECT_EQ(0, mesa_cache_db_win32_flock(a, LOCK_EX));

   intptr_t handle_b = _get_osfhandle(_fileno(b));
   ASSERT_NE(handle_b, (intptr_t)-1);

   OVERLAPPED overlapped = { 0 };
   overlapped.Offset = MESA_CACHE_DB_WIN32_LOCK_OFFSET_LOW;
   overlapped.OffsetHigh = MESA_CACHE_DB_WIN32_LOCK_OFFSET_HIGH;

   /* A 持锁期间，B 试锁失败，但数据区仍可读写。 */
   BOOL locked = LockFileEx((HANDLE)handle_b,
                            LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                            0, MESA_CACHE_DB_WIN32_LOCK_LENGTH, 0,
                            &overlapped);
   DWORD lock_error = GetLastError();
   EXPECT_FALSE(locked);
   EXPECT_EQ((DWORD)ERROR_LOCK_VIOLATION, lock_error);

   uint8_t written[16];
   uint8_t read_back[16];
   memset(written, 0x5c, sizeof(written));

   ASSERT_EQ(0, fseek(b, 0, SEEK_SET));
   ASSERT_EQ(sizeof(written), fwrite(written, 1, sizeof(written), b));
   ASSERT_EQ(0, fflush(b));
   ASSERT_EQ(0, fseek(b, 0, SEEK_SET));
   ASSERT_EQ(sizeof(read_back), fread(read_back, 1, sizeof(read_back), b));
   EXPECT_EQ(0, memcmp(written, read_back, sizeof(written)));

   /* A 解锁后 B 能锁上。 */
   EXPECT_EQ(0, mesa_cache_db_win32_flock(a, LOCK_UN));

   OVERLAPPED overlapped_again = { 0 };
   overlapped_again.Offset = MESA_CACHE_DB_WIN32_LOCK_OFFSET_LOW;
   overlapped_again.OffsetHigh = MESA_CACHE_DB_WIN32_LOCK_OFFSET_HIGH;

   locked = LockFileEx((HANDLE)handle_b,
                       LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                       0, MESA_CACHE_DB_WIN32_LOCK_LENGTH, 0,
                       &overlapped_again);
   EXPECT_TRUE(locked);
   if (locked) {
      UnlockFileEx((HANDLE)handle_b, 0, MESA_CACHE_DB_WIN32_LOCK_LENGTH, 0,
                   &overlapped_again);
   }

   fclose(a);
   fclose(b);
}

TEST(MesaCacheDb, SizeLimitClamp)
{
   reset_tmp_dir();

   struct mesa_cache_db db;
   zero_db(&db);
   ASSERT_TRUE(mesa_cache_db_open(&db, tmp_dir));

   const struct {
      uint64_t requested;
      uint64_t expected;
      unsigned long clamped;
      unsigned long reasons;
   } cases[] = {
      { 21474836u, 21474836u, 0, 0 },
      { 1073741824u, 1073741824u, 0, 0 },
      { 1073741825u, 1073741824u, 1, 1 },
      { 4294967296ull, 1073741824u, 2, 1 },
   };

   for (const auto &c : cases) {
      mesa_cache_db_set_size_limit(&db, c.requested);
      EXPECT_EQ(c.expected, db.max_cache_size);
      EXPECT_EQ(c.clamped, mesa_cache_db_win32_clamp_part_size_count());
      EXPECT_EQ(c.reasons, mesa_cache_db_win32_clamp_reason_count());
   }

   mesa_cache_db_close(&db);
}
#endif
