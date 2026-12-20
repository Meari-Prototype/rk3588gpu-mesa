/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * OpenCL 设备标识的 PC 单测（meson test，仅 x64 host）。
 *
 * 拼法与驱动共用一份：pan_device_id.h 的 panfrost_device_uuid_fill /
 * panfrost_luid_fill / panfrost_luid_valid / panfrost_device_node_mask /
 * panfrost_driver_id_string / panfrost_driver_uuid_fill，pan_screen.c 的回调
 * 逐个调它们。
 *
 * 驱动 UUID 的串与取法在 src/panfrost/lib/pan_driver_uuid.h：OpenCL 一侧
 * （pan_screen.c 的 panfrost_get_driver_uuid）与 PanVK 一侧
 * （panvk_vX_physical_device.c 填的 driverUUID）都调那里。第 4 组用例对同一组
 * 版本号与提交号把两侧各算一遍，要求串逐字节相同、16 字节逐字节相同，并且串里
 * 不含编译时刻（时刻写作 HH:MM:SS，串里不出现冒号）。
 *
 * 输入取开发板的真实值：
 *   设备号 0xa8670005
 *   LUID   00000000:0000ac59
 *   同一个 LUID 的另一种写法 luid=0x00000000:0x0000ac59
 * 另一次启动的 LUID 00000000:0000abc4 也输入一遍
 *
 * 设备 UUID 的期望值由 PanVK 那份结构体自己算出来，再与函数的输出逐字节比对：
 * 两边拼法不同就报错，改一边不改另一边也报错。
 * 文档：CMP-FEAT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_device_id.h"
#include "util/mesa-sha1.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* ---- 1. 设备 UUID：与 PanVK 的匿名结构体逐字节相同 ---- */

static void
test_device_uuid(void)
{
   /* PanVK 的那份结构体，原样抄一份：sizeof 必须是 16，填充字节为 0。
    * （src/panfrost/vulkan/panvk_vX_physical_device.c 的 get_physical_device_properties） */
   const struct {
      uint16_t vendor_id;
      uint32_t device_id;
      uint8_t pad[8];
   } panvk = {
      .vendor_id = PAN_DEVICE_ARM_VENDOR_ID,
      .device_id = 0xa8670005, /* 开发板 */
   };

   uint8_t expected[PAN_DEVICE_UUID_SIZE];
   uint8_t uuid[PAN_DEVICE_UUID_SIZE];

   CHECK(sizeof(panvk) == PAN_DEVICE_UUID_SIZE);
   memcpy(expected, &panvk, sizeof(expected));
   panfrost_device_uuid_fill(PAN_DEVICE_ARM_VENDOR_ID, 0xa8670005, uuid);
   CHECK(memcmp(uuid, expected, sizeof(uuid)) == 0);

   /* 期望值逐字节写出来：厂商号 B5 13、填充 00 00、设备号 05 00 67 A8、8 字节 0 */
   static const uint8_t board_bytes[PAN_DEVICE_UUID_SIZE] = {
      0xb5, 0x13, 0x00, 0x00, 0x05, 0x00, 0x67, 0xa8,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(uuid, board_bytes, sizeof(uuid)) == 0);

   /* 别的设备号：高字节落在第 7 字节，厂商号高字节落在第 1 字节 */
   panfrost_device_uuid_fill(0xABCD, 0x12345678, uuid);
   static const uint8_t other_bytes[PAN_DEVICE_UUID_SIZE] = {
      0xcd, 0xab, 0x00, 0x00, 0x78, 0x56, 0x34, 0x12,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(uuid, other_bytes, sizeof(uuid)) == 0);

   /* 从 16 字节读回厂商号与设备号，与输入相同 */
   CHECK((uint16_t)(uuid[0] | (uuid[1] << 8)) == 0xABCD);
   CHECK((uint32_t)(uuid[4] | (uuid[5] << 8) | (uuid[6] << 16) |
                    ((uint32_t)uuid[7] << 24)) == 0x12345678u);
}

/* ---- 2. 设备 LUID：开发板真实值，8 字节内存序与 PanVK 的 deviceLUID 相同 ---- */

static void
test_luid(void)
{
   uint8_t luid[PAN_DEVICE_LUID_SIZE];

   /* 开发板的 LUID 00000000:0000ac59：高 32 位 0、低 32 位 0xac59，小端 8 字节
 */
   panfrost_luid_fill(0x000000000000ac59ull, luid);
   static const uint8_t ac59[PAN_DEVICE_LUID_SIZE] = {
      0x59, 0xac, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, ac59, sizeof(luid)) == 0);

   /* 另一次启动的 LUID 00000000:0000abc4  */
   panfrost_luid_fill(0x000000000000abc4ull, luid);
   static const uint8_t abc4[PAN_DEVICE_LUID_SIZE] = {
      0xc4, 0xab, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, abc4, sizeof(luid)) == 0);

   /* 高 32 位非 0：落进第 4~7 字节，低 32 位仍在第 0~3 字节 */
   panfrost_luid_fill(0x000000010000ac59ull, luid);
   static const uint8_t high_part[PAN_DEVICE_LUID_SIZE] = {
      0x59, 0xac, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, high_part, sizeof(luid)) == 0);

   /* 从 8 字节读回 u64，与输入相同 */
   CHECK((((uint64_t)luid[7] << 56) | ((uint64_t)luid[6] << 48) |
          ((uint64_t)luid[5] << 40) | ((uint64_t)luid[4] << 32) |
          ((uint64_t)luid[3] << 24) | ((uint64_t)luid[2] << 16) |
          ((uint64_t)luid[1] << 8) | (uint64_t)luid[0]) ==
         0x000000010000ac59ull);

   /* 同一个输入取两次得到同一个 8 字节 */
   uint8_t again[PAN_DEVICE_LUID_SIZE];
   panfrost_luid_fill(0x000000010000ac59ull, again);
   CHECK(memcmp(luid, again, sizeof(luid)) == 0);
}

/* ---- 3. 节点掩码：LUID 有效时恰有一位为 1，无效时为 0 ---- */

/* OpenCL 一致性测试 computeinfo 的 device_uuid 用例对有效 LUID 的判定：掩码里
 * 为 1 的位数必须是 1 */
static unsigned
node_mask_bit_count(uint32_t mask)
{
   unsigned count = 0;

   for (; mask; mask &= mask - 1)
      ++count;
   return count;
}

static void
test_node_mask_valid_luid(void)
{
   /* 开发板实测：CL_DEVICE_LUID_KHR 的 8 字节是 da b7 00 00 00 00 00 00，即
    * LUID 00000000:0000b7da，当时 CL_DEVICE_LUID_VALID_KHR 为真而节点掩码报
    * 00000000，一致性测试判失败。另两个是别的两次启动的 LUID，再加只有高 32 位
    * 非 0 的一个 */
   static const uint64_t valid_luids[] = {
      0x000000000000b7daull,
      0x000000000000ac59ull,
      0x000000000000abc4ull,
      0x0000000100000000ull,
   };

   for (unsigned i = 0; i < sizeof(valid_luids) / sizeof(valid_luids[0]); i++) {
      uint32_t mask = panfrost_device_node_mask(valid_luids[i]);

      CHECK(panfrost_luid_valid(valid_luids[i]));
      /* 单 GPU 节点：节点 0，与 PanVK 的 deviceNodeMask 同值 */
      if (mask != 1u || node_mask_bit_count(mask) != 1) {
         fprintf(stderr,
                 "FAIL %s:%d: node mask 0x%08x (%u bits set) for valid LUID "
                 "0x%016llx, expected 0x00000001\n",
                 __FILE__, __LINE__, mask, node_mask_bit_count(mask),
                 (unsigned long long)valid_luids[i]);
         ++g_failures;
      }
   }
}

static void
test_node_mask_invalid_luid(void)
{
   /* LUID 为 0：内核设备对象不走 WDDM 后端，屏不报 LUID，掩码按规定报 0 */
   CHECK(!panfrost_luid_valid(0));
   CHECK(panfrost_device_node_mask(0) == 0u);
}

/* ---- 4. 驱动 UUID：版本号与提交号取摘要的前 16 字节，与 PanVK 同一串同一取法 ---- */

static void
test_driver_uuid(void)
{
   char id[PAN_DRIVER_ID_STRING_SIZE];
   char id_vk[PAN_DRIVER_UUID_STRING_SIZE];
   uint8_t digest[SHA1_DIGEST_LENGTH];
   uint8_t uuid[PAN_DEVICE_UUID_SIZE];
   uint8_t uuid_other[PAN_DEVICE_UUID_SIZE];
   uint8_t uuid_vk[PAN_DRIVER_UUID_SIZE];

   /* 本构建的版本号与提交号的写法：版本号 "26.0.8"，提交号 " (git-<10 位>)"
    * （bin/git_sha1_gen.py）。串只有这两段，由 panfrost_driver_id_string 拼出
    * （实现是 src/panfrost/lib/pan_driver_uuid.h 的 pan_driver_uuid_string） */
   panfrost_driver_id_string(id, sizeof(id), "26.0.8", " (git-e19befc06d)");
   CHECK(strcmp(id, "26.0.8 (git-e19befc06d)") == 0);
   /* 串里不含编译时刻：时刻写作 HH:MM:SS，串里不出现冒号；也不含驱动名与构建
    * 目录（长度正好是两段之和） */
   CHECK(strchr(id, ':') == NULL);
   CHECK(strlen(id) == strlen("26.0.8") + strlen(" (git-e19befc06d)"));

   /* 写死的值是这条串的摘要的前 16 字节。串或取几字节一变，这里就对不上。摘要共
    * 32 字节：mesa 的 _mesa_sha1_compute 在本版算的是 BLAKE3
    * （src/util/sha1/sha1.h 的 SHA1_DIGEST_LENGTH） */
   _mesa_sha1_compute(id, strlen(id), digest);
   static const uint8_t digest_prefix[PAN_DEVICE_UUID_SIZE] = {
      0x02, 0x85, 0xf2, 0xbf, 0x94, 0x0b, 0x57, 0x7e,
      0x81, 0x17, 0x0b, 0x16, 0x11, 0x5f, 0xd7, 0x00,
   };
   if (memcmp(digest, digest_prefix, sizeof(digest_prefix)) != 0) {
      fprintf(stderr, "FAIL %s:%d: digest=", __FILE__, __LINE__);
      for (unsigned i = 0; i < SHA1_DIGEST_LENGTH; i++)
         fprintf(stderr, "%02x", digest[i]);
      fprintf(stderr, " str=\"%s\"\n", id);
      ++g_failures;
   }

   panfrost_driver_uuid_fill(digest, uuid);
   CHECK(memcmp(uuid, digest_prefix, sizeof(uuid)) == 0);
   /* 只取前 16 字节，摘要的第 17～32 字节不进 UUID */
   CHECK(memcmp(uuid, digest, sizeof(uuid)) == 0);

   /* 两侧同一串同一取法：PanVK 一侧与 OpenCL 一侧都调 pan_driver_uuid
    * （panvk_vX_physical_device.c 填的 driverUUID 与 pan_screen.c 的
    * panfrost_get_driver_uuid），交回的串与 16 字节要与上面逐字节相同 */
   pan_driver_uuid(id_vk, sizeof(id_vk), "26.0.8", " (git-e19befc06d)",
                   uuid_vk);
   CHECK(strcmp(id_vk, id) == 0);
   CHECK(memcmp(uuid_vk, uuid, sizeof(uuid)) == 0);
   CHECK(memcmp(uuid_vk, digest_prefix, sizeof(uuid_vk)) == 0);

   /* 提交号一变，UUID 就变 */
   panfrost_driver_id_string(id, sizeof(id), "26.0.8", " (git-0000000000)");
   _mesa_sha1_compute(id, strlen(id), digest);
   panfrost_driver_uuid_fill(digest, uuid_other);
   CHECK(memcmp(uuid, uuid_other, sizeof(uuid)) != 0);

   /* 取不到提交号时串里只剩版本号，同一版本的构建仍是同一个 UUID */
   panfrost_driver_id_string(id, sizeof(id), "26.0.8", "");
   CHECK(strcmp(id, "26.0.8") == 0);
   _mesa_sha1_compute(id, strlen(id), digest);
   panfrost_driver_uuid_fill(digest, uuid_other);
   CHECK(memcmp(uuid, uuid_other, sizeof(uuid)) != 0);

   /* 同一个串算两次得到同一个 UUID */
   _mesa_sha1_compute(id, strlen(id), digest);
   panfrost_driver_uuid_fill(digest, uuid);
   CHECK(memcmp(uuid, uuid_other, sizeof(uuid)) == 0);
}

int
main(void)
{
   test_device_uuid();
   test_luid();
   test_node_mask_valid_luid();
   test_node_mask_invalid_luid();
   test_driver_uuid();

   if (g_failures) {
      fprintf(stderr, "pan_device_id_test: %d failure(s)\n", g_failures);
      return 1;
   }

   printf("pan_device_id_test: all checks passed\n");
   return 0;
}
