/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 队列族表与族号换算的主机单测族号与种类分开）。
 *
 * 被测的是 panvk_queue_family_table_build 与 panvk_queue_family_kind：前者按"报不
 * 报"给报出的种类依次编号，后者把应用给的族号换成种类。
 *
 * 入参取真实值：
 *   - 开发板实测报出两族：族 0 图形计算传输、族 1 视频解码（稀疏绑定的族不出现，
 *     Windows 上稀疏绑定关）；解码就绪位取 PANVK_VIDEO_CODECS_READY（六种解码格式
 *     都报）；
 *   - 编码就绪位取 PANVK_VIDEO_CODECS_ENC_READY（现在两位都已置：H.264 与 H.265）；
 *     "编码一位都不报"的起点一档传入 0，两位都报的一档传入 true，各走一遍；
 *   - 族号与种类的编号取 panvk_device.h 的枚举（Windows：GPU = 0、VIDEO_DECODE =
 *     1、BIND = 2、VIDEO_ENCODE = 3），解码工作流的单测也按它给族号。
 *
 * 用例是表中的六例：起点（编码就绪位全 0、解码照报，与开发板实测的报出逐项
 * 相同）、只有 GPU、GPU 与编码（解码不报）、三者齐、非 Windows 的 GPU 与 BIND、
 * 换算函数传入族号 = 个数与 VK_QUEUE_FAMILY_IGNORED。
 *
 * 另按第 3 例的族表核对建设备时给族 1 建的是编码队列：建设备（panvk_vX_device.c
 * 的 pQueueCreateInfos 循环）对每个 create info 先经同一个换算取种类，再用
 * &device->queue_families[kind] 取队列族的格子。panvk_queue_create 是那个文件里的
 * 静态函数，要整台设备（vk_queue_init、内核设备、显存池、元命令）才驱动得起来，
 * 主机单测没有这一层，且编码族的建队列入口在编码族报出之前一律拒绝，因此这里核对
 * 建设备那段用的换算与下标表达式本身：族 1 换成编码族，按种类取到的格子是编码族的
 * 格子，而按应用族号 1 取到的格子不是它——误用族号当下标会建错队列。
 *
 * 越界那一例把 fd 2 换到临时文件后数行数：日志经 mesa 的文件 logger 写到 stderr
 * （util/log.c），同一原因只在第一次写全文。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#include <io.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"

#include "panvk_device.h"
#include "panvk_physical_device.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 日志抓取：把 fd 2 换到临时文件，结束时读回 */
static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[8192];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      printf("log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

/* 子串 needle 在 hay 中出现的次数 */
static unsigned
count_of(const char *hay, const char *needle)
{
   unsigned n = 0;

   for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle))
      n++;

   return n;
}

/* 假物理设备：只填族表，其余清零。换算函数只读族表与日志里的对象地址。 */
static struct panvk_physical_device *
fake_pdev(struct panvk_queue_family_table table)
{
   struct panvk_physical_device *pdev = malloc(sizeof(*pdev));

   if (pdev == NULL) {
      printf("out of memory for the fake physical device\n");
      exit(1);
   }

   memset(pdev, 0, sizeof(*pdev));
   pdev->queue_families = table;
   return pdev;
}

/* 一张族表：个数与每族的种类都要对，报出的族数之后一律填 COUNT。 */
static void
check_table(const char *what, const struct panvk_queue_family_table *table,
            uint32_t want_count, const enum panvk_queue_family *want_kinds)
{
   CHECK(table->count == want_count, "%s: table has %u families, want %u", what,
         table->count, want_count);

   for (uint32_t i = 0; i < MIN2(table->count, want_count); i++) {
      CHECK(table->kinds[i] == (uint8_t)want_kinds[i],
            "%s: family %u is kind %u, want kind %u", what, i,
            (unsigned)table->kinds[i], (unsigned)want_kinds[i]);
   }

   for (uint32_t i = table->count; i < PANVK_QUEUE_FAMILY_KIND_MAX; i++) {
      CHECK(table->kinds[i] == (uint8_t)PANVK_QUEUE_FAMILY_COUNT,
            "%s: slot %u after the %u reported families is %u, want kind %u",
            what, i, table->count, (unsigned)table->kinds[i],
            (unsigned)PANVK_QUEUE_FAMILY_COUNT);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 1：起点（编码就绪位全 0、解码照报）与开发板实测的报出逐项相同   */
/* ------------------------------------------------------------------ */

static void
test_start_table(void)
{
   /* 开发板实测：族 0 图形计算传输、族 1 视频解码，稀疏绑定的族不出现。起点的族表
    * 与它逐项相同。 */
   static const enum panvk_queue_family want[] = {
      PANVK_QUEUE_FAMILY_GPU,
      PANVK_QUEUE_FAMILY_VIDEO_DECODE,
   };
   struct panvk_queue_family_table table;

   /* 编码就绪位现在两位都已置（H.264 与 H.265 各置一位，见
    * panvk_video.h）。这一例传入"编码一位都不报"的一档（解码照报），核的是起点的那张
    * 族表，因此与编译期的就绪位取值无关；另核 H.265 的位已跟着置。 */
   CHECK((PANVK_VIDEO_CODECS_ENC_READY & PANVK_VIDEO_CODEC_ENC_H265) != 0u,
         "the H.265 ready bit is 0 after its translate exists (mask 0x%x)",
         (unsigned)PANVK_VIDEO_CODECS_ENC_READY);

   const uint32_t count = panvk_queue_family_table_build(
      &table, false, PANVK_VIDEO_CODECS_READY, false);

   CHECK(count == ARRAY_SIZE(want),
         "the start reports %u queue families, the board reported %u", count,
         (unsigned)ARRAY_SIZE(want));
   check_table("start", &table, ARRAY_SIZE(want), want);
}

/* ------------------------------------------------------------------ */
/* 用例 2：只有 GPU                                                   */
/* ------------------------------------------------------------------ */

static void
test_gpu_only(void)
{
   static const enum panvk_queue_family want[] = {
      PANVK_QUEUE_FAMILY_GPU,
   };
   struct panvk_queue_family_table table;

   const uint32_t count = panvk_queue_family_table_build(&table, false, 0, false);

   CHECK(count == 1, "no video reports %u queue families, want 1 (GPU)", count);
   check_table("gpu only", &table, ARRAY_SIZE(want), want);
}

/* ------------------------------------------------------------------ */
/* 用例 3：GPU 与编码（解码不报），族 1 是编码族，没有空洞            */
/* ------------------------------------------------------------------ */

static void
test_encode_without_decode(void)
{
   static const enum panvk_queue_family want[] = {
      PANVK_QUEUE_FAMILY_GPU,
      PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
   };
   struct panvk_queue_family_table table;

   const uint32_t count = panvk_queue_family_table_build(&table, false, 0, true);

   CHECK(count == 2, "encode without decode reports %u queue families, want 2",
         count);
   check_table("encode only", &table, ARRAY_SIZE(want), want);

   CHECK(table.kinds[1] != (uint8_t)PANVK_QUEUE_FAMILY_VIDEO_DECODE,
         "family 1 is the video decode kind while decode is not reported");
}

/* ------------------------------------------------------------------ */
/* 用例 4：GPU、解码、编码，族 2 是编码族                              */
/* ------------------------------------------------------------------ */

static void
test_decode_and_encode(void)
{
   static const enum panvk_queue_family want[] = {
      PANVK_QUEUE_FAMILY_GPU,
      PANVK_QUEUE_FAMILY_VIDEO_DECODE,
      PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
   };
   struct panvk_queue_family_table table;

   const uint32_t count = panvk_queue_family_table_build(
      &table, false, PANVK_VIDEO_CODECS_READY, true);

   CHECK(count == 3, "decode plus encode reports %u queue families, want 3",
         count);
   check_table("decode plus encode", &table, ARRAY_SIZE(want), want);
}

/* ------------------------------------------------------------------ */
/* 用例 5：非 Windows 的组合 GPU 与 BIND，族 1 是 BIND                 */
/* ------------------------------------------------------------------ */

static void
test_gpu_and_bind(void)
{
   /* Windows 上稀疏绑定关、BIND 族不报（panvk_vX_physical_device.c 的 has_sparse）；
    * 这一例传入的是会报 BIND 的目标的组合，次序里 BIND 排在两个视频族之后。 */
   static const enum panvk_queue_family want[] = {
      PANVK_QUEUE_FAMILY_GPU,
      PANVK_QUEUE_FAMILY_BIND,
   };
   struct panvk_queue_family_table table;

   const uint32_t count = panvk_queue_family_table_build(&table, true, 0, false);

   CHECK(count == 2, "sparse binding without video reports %u families, want 2",
         count);
   check_table("gpu and bind", &table, ARRAY_SIZE(want), want);
}

/* ------------------------------------------------------------------ */
/* 用例 6：换算函数传入族号 = 个数与 VK_QUEUE_FAMILY_IGNORED             */
/* ------------------------------------------------------------------ */

static void
test_out_of_range(void)
{
   struct panvk_queue_family_table table;

   /* 第 4 例的族表：GPU、解码、编码三族。 */
   const uint32_t count = panvk_queue_family_table_build(
      &table, false, PANVK_VIDEO_CODECS_READY, true);
   struct panvk_physical_device *pdev = fake_pdev(table);

   /* 报出的族内：族号换成种类。 */
   CHECK(panvk_queue_family_kind(pdev, 0) == PANVK_QUEUE_FAMILY_GPU,
         "family 0 is kind %u, want GPU", (unsigned)panvk_queue_family_kind(pdev, 0));
   CHECK(panvk_queue_family_kind(pdev, 1) == PANVK_QUEUE_FAMILY_VIDEO_DECODE,
         "family 1 is kind %u, want video decode",
         (unsigned)panvk_queue_family_kind(pdev, 1));
   CHECK(panvk_queue_family_kind(pdev, 2) == PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
         "family 2 is kind %u, want video encode",
         (unsigned)panvk_queue_family_kind(pdev, 2));

   /* 没运行 panvk_physical_device_init 的假设备没有族表：族号即种类编号（解码工作
    * 流的命令池单测按它给族号）。 */
   struct panvk_physical_device *fresh = fake_pdev((struct panvk_queue_family_table){0});

   CHECK(panvk_queue_family_kind(fresh, PANVK_QUEUE_FAMILY_VIDEO_DECODE) ==
            PANVK_QUEUE_FAMILY_VIDEO_DECODE,
         "an unbuilt table maps family %u to kind %u, want the same kind",
         (unsigned)PANVK_QUEUE_FAMILY_VIDEO_DECODE,
         (unsigned)panvk_queue_family_kind(fresh, PANVK_QUEUE_FAMILY_VIDEO_DECODE));

   /* 族号 = 个数、VK_QUEUE_FAMILY_IGNORED、以及没有族表时的族号 = 种类个数：
    * 都回 COUNT，同一原因只写一行。 */
   cap_begin();
   CHECK(panvk_queue_family_kind(pdev, count) == PANVK_QUEUE_FAMILY_COUNT,
         "family index %u (the family count) is kind %u, want %u", count,
         (unsigned)panvk_queue_family_kind(pdev, count),
         (unsigned)PANVK_QUEUE_FAMILY_COUNT);
   CHECK(panvk_queue_family_kind(pdev, VK_QUEUE_FAMILY_IGNORED) ==
            PANVK_QUEUE_FAMILY_COUNT,
         "VK_QUEUE_FAMILY_IGNORED is kind %u, want %u",
         (unsigned)panvk_queue_family_kind(pdev, VK_QUEUE_FAMILY_IGNORED),
         (unsigned)PANVK_QUEUE_FAMILY_COUNT);
   CHECK(panvk_queue_family_kind(fresh, PANVK_QUEUE_FAMILY_COUNT) ==
            PANVK_QUEUE_FAMILY_COUNT,
         "an unbuilt table maps family %u to kind %u, want %u",
         (unsigned)PANVK_QUEUE_FAMILY_COUNT,
         (unsigned)panvk_queue_family_kind(fresh, PANVK_QUEUE_FAMILY_COUNT),
         (unsigned)PANVK_QUEUE_FAMILY_COUNT);
   const char *log = cap_end();

   CHECK(count_of(log, "queueFamilyIndex") == 1,
         "out-of-range family indexes wrote %u lines, want 1",
         count_of(log, "queueFamilyIndex"));
   CHECK(strstr(log, "value=3") != NULL,
         "the line does not name the family index 3: %s", log);
   CHECK(strstr(log, "reported=3") != NULL,
         "the line does not name the reported family count 3: %s", log);

   free(fresh);
   free(pdev);
}

/* ------------------------------------------------------------------ */
/* 另：第 3 例的族表上，建设备按种类取下标，族 1 落在编码族的格子上    */
/* ------------------------------------------------------------------ */

static void
test_family_one_is_encode(void)
{
   struct panvk_queue_family_table table;
   enum panvk_queue_family kind;
   struct panvk_device *dev;
   struct panvk_device_queue_family *qf;

   /* 第 3 例的族表：GPU 与编码，解码不报。 */
   panvk_queue_family_table_build(&table, false, 0, true);
   struct panvk_physical_device *pdev = fake_pdev(table);

   CHECK(pdev->queue_families.count == 2,
         "the encode-only table has %u families, want 2",
         pdev->queue_families.count);

   /* 建设备循环的第一步：应用给的族号 1 换成种类。 */
   kind = panvk_queue_family_kind(pdev, 1);
   CHECK(kind == PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
         "family 1 is kind %u, want video encode kind %u", (unsigned)kind,
         (unsigned)PANVK_QUEUE_FAMILY_VIDEO_ENCODE);

   /* 建设备循环的第二步：&device->queue_families[kind]。用一个只填这一段的设备核
    * 编码族的格子被写到、解码族的格子与按应用族号 1 取到的格子都没被碰。 */
   dev = calloc(1, sizeof(*dev));
   if (dev == NULL) {
      printf("out of memory for the fake device\n");
      exit(1);
   }

   qf = &dev->queue_families[kind];
   qf->queue_count++;

   CHECK(&dev->queue_families[PANVK_QUEUE_FAMILY_VIDEO_ENCODE] == qf,
         "the slot for kind %u is not the encode slot", (unsigned)kind);
   CHECK(dev->queue_families[PANVK_QUEUE_FAMILY_VIDEO_ENCODE].queue_count == 1,
         "%u encode families would be built, want 1",
         dev->queue_families[PANVK_QUEUE_FAMILY_VIDEO_ENCODE].queue_count);
   CHECK(dev->queue_families[PANVK_QUEUE_FAMILY_VIDEO_DECODE].queue_count == 0,
         "%u decode families would be built while decode is not reported, want 0",
         dev->queue_families[PANVK_QUEUE_FAMILY_VIDEO_DECODE].queue_count);

   /* 误用应用族号当下标时落到的格子不是编码族的格子。这两个数不相等，才说明
    * 这一例分得开"按种类取下标"与"按族号取下标"。 */
   CHECK((uint32_t)PANVK_QUEUE_FAMILY_VIDEO_ENCODE != 1u,
         "the encode kind is %u, equal to the app family number 1, so this case "
         "cannot tell kind indexing from family-number indexing apart",
         (unsigned)PANVK_QUEUE_FAMILY_VIDEO_ENCODE);
   CHECK(&dev->queue_families[1] != qf,
         "the slot indexed by the app family number 1 is the encode slot");
   CHECK(dev->queue_families[1].queue_count == 0,
         "%u families landed in the slot indexed by the app family number 1, "
         "want 0",
         dev->queue_families[1].queue_count);

   free(dev);
   free(pdev);
}

int
main(void)
{
   test_start_table();
   test_gpu_only();
   test_encode_without_decode();
   test_decode_and_encode();
   test_gpu_and_bind();
   test_out_of_range();
   test_family_one_is_encode();

   if (failures == 0)
      printf("panvk_video_enc_family: all checks passed\n");
   else
      printf("panvk_video_enc_family: %d check(s) failed\n", failures);

   return failures == 0 ? 0 : 1;
}
