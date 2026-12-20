// Copyright © 2024 Collabora, Ltd.
// SPDX-License-Identifier: MIT

#include <gtest/gtest.h>
#include "memstream.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>

/* 数出临时目录里由 GetTempFileName 生成的 MEM????.tmp 文件个数。 */
static size_t
count_memstream_temp_files()
{
    char path[MAX_PATH];
    DWORD len = GetTempPathA(MAX_PATH, path);
    if (len == 0 || len >= MAX_PATH)
        return 0;

    strcat_s(path, MAX_PATH, "MEM????.tmp");

    size_t count = 0;
    WIN32_FIND_DATAA data;
    HANDLE find = FindFirstFileA(path, &data);
    if (find == INVALID_HANDLE_VALUE)
        return 0;

    do {
        count++;
    } while (FindNextFileA(find, &data));

    FindClose(find);
    return count;
}
#endif

class MemStreamTest : public ::testing::Test {
protected:
    struct u_memstream mem;
    char *buffer;
    size_t size;

    MemStreamTest() : buffer(nullptr), size(0) {
        u_memstream_open(&mem, &buffer, &size);
    }

    ~MemStreamTest() {
        u_memstream_close(&mem);
        free(buffer);
    }

    void resetStream() {
        u_memstream_close(&mem);
        free(buffer);
        buffer = nullptr;
        size = 0;
        u_memstream_open(&mem, &buffer, &size);
    }
};

TEST_F(MemStreamTest, OpenStream) {
    EXPECT_NE(mem.f, nullptr);
    EXPECT_EQ(size, 0);
}

TEST_F(MemStreamTest, WriteAndFlush) {
    const char *data = "Hello, world!";
    size_t data_len = strlen(data);

    EXPECT_EQ(fwrite(data, 1, data_len, mem.f), data_len);
    EXPECT_EQ(u_memstream_flush(&mem), 0);

    EXPECT_STREQ(buffer, data);
    EXPECT_EQ(size, data_len);
}

TEST_F(MemStreamTest, ResetStream) {
    const char *data = "Hello, world!";
    size_t data_len = strlen(data);

    EXPECT_EQ(fwrite(data, 1, data_len, mem.f), data_len);
    EXPECT_EQ(u_memstream_flush(&mem), 0);

    EXPECT_STREQ(buffer, data);
    EXPECT_EQ(size, data_len);

    resetStream();

    EXPECT_EQ(size, 0);
}

TEST_F(MemStreamTest, WriteAfterReset) {
    const char *data1 = "Hello, world!";
    const char *data2 = "New data";
    size_t data1_len = strlen(data1);
    size_t data2_len = strlen(data2);

    EXPECT_EQ(fwrite(data1, 1, data1_len, mem.f), data1_len);
    EXPECT_EQ(u_memstream_flush(&mem), 0);

    EXPECT_STREQ(buffer, data1);
    EXPECT_EQ(size, data1_len);

    resetStream();

    EXPECT_EQ(size, 0);

    EXPECT_EQ(fwrite(data2, 1, data2_len, mem.f), data2_len);
    EXPECT_EQ(u_memstream_flush(&mem), 0);

    EXPECT_STREQ(buffer, data2);
    EXPECT_EQ(size, data2_len);
}

TEST_F(MemStreamTest, MultipleFlushes) {
    const char *data = "Hello, world!";
    size_t data_len = strlen(data);

    EXPECT_EQ(fwrite(data, 1, data_len, mem.f), data_len);
    EXPECT_EQ(u_memstream_flush(&mem), 0);

    EXPECT_STREQ(buffer, data);
    EXPECT_EQ(size, data_len);

    EXPECT_EQ(u_memstream_flush(&mem), 0);

    EXPECT_STREQ(buffer, data);
    EXPECT_EQ(size, data_len);
}

/* Windows 上 u_memstream 用临时文件实现。一次打开、写入、关闭之后，临时目录里
 * 不应多出 MEM????.tmp 文件；进程中途被结束时，该文件同样由系统删除。 */
TEST(MemStreamTempFileTest, NoTempFileLeftAfterClose)
{
#ifndef _WIN32
    GTEST_SKIP() << "非 Windows 平台使用 open_memstream，不创建临时文件";
#else
    const size_t before = count_memstream_temp_files();

    struct u_memstream mem;
    char *buffer = nullptr;
    size_t size = 0;

    ASSERT_TRUE(u_memstream_open(&mem, &buffer, &size));

    const char *data = "Hello, world!";
    const size_t data_len = strlen(data);
    ASSERT_EQ(fwrite(data, 1, data_len, mem.f), data_len);

    u_memstream_close(&mem);

    /* 关闭时仍须把内容读到调用者的缓冲区。 */
    ASSERT_NE(buffer, nullptr);
    EXPECT_STREQ(buffer, data);
    EXPECT_EQ(size, data_len);
    free(buffer);

    EXPECT_LE(count_memstream_temp_files(), before);
#endif
}
